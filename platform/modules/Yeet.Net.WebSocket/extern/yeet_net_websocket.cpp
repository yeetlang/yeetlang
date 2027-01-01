// yeet_net_websocket.cpp — RFC 6455 ws:// client + server over net Socket.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_net_websocket.h"
#include "yeet_foundation_crypto.h"     // Base64Impl, Random

#include <atomic>
#include <cstdint>
#include <cstring>
#include <sys/socket.h>   // shutdown, SO_RCVTIMEO
#include <netinet/in.h>
#include <netinet/tcp.h>  // TCP_KEEPIDLE …
#include <sys/time.h>

// ADV-§3 / ADV-#4: a peer chooses the 64-bit frame length, so an unbounded
// Bytes(len) allocation (and, for fragmented messages, an unbounded accumulator)
// is reachable before any authentication. Cap both. The high bit of the 8-byte
// length also makes (int64_t)len negative, which the old reader accepted as an
// empty frame and desynced the stream; the per-frame cap below rejects it since
// any such value is far above the cap. Both limits are overridable at compile
// time for an application that genuinely needs larger frames.
// a single handshake header line is bounded, so a peer that
// opens a connection and streams bytes with no newline can't grow the line buffer
// without limit (the repro drove RSS past 387 MB). A real handshake line is tiny.
#ifndef YEET_NET_WS_MAX_HANDSHAKE_LINE
#define YEET_NET_WS_MAX_HANDSHAKE_LINE (64u * 1024u)   // 64 KiB per header line
#endif
// How long the opening handshake may take, on either side, in milliseconds (review
// W-2). Over plain ws:// there was no limit at all: a server that accepted
// the TCP connection and said nothing held WebSocket connect: for ever, and a client
// that connected and sent nothing held WebSocket accept: — one silent peer, one stuck
// thread. (wss:// had the TLS layer's 30 s.)
#ifndef YEET_NET_WS_HANDSHAKE_TIMEOUT_MS
#define YEET_NET_WS_HANDSHAKE_TIMEOUT_MS 30000
#endif
#ifndef YEET_NET_WEBSOCKET_MAX_FRAME_BYTES
#define YEET_NET_WEBSOCKET_MAX_FRAME_BYTES (16u * 1024u * 1024u)   // 16 MiB per frame
#endif
#ifndef YEET_NET_WEBSOCKET_MAX_MESSAGE_BYTES
#define YEET_NET_WEBSOCKET_MAX_MESSAGE_BYTES (16u * 1024u * 1024u) // 16 MiB per reassembled message
#endif

namespace Yeet::Net::WebSocket {

// ---- SHA-1 (handshake only) -------------------------------------------------
// SHA-1 is cryptographically retired; it is used here because the WebSocket accept-key
// (RFC 6455 §1.3) is defined in terms of it. Computed by OpenSSL through Foundation.Crypto
// (which this module already links); the hand-written SHA-1 that stood here until the
// review of is gone — one less private copy of a hash function.
namespace {
::std::string sha1_raw(const ::std::string& msg) {
    ::Yeet::Core::Bytes d = ::Yeet::Foundation::Crypto::Hash::digest(::Yeet::Core::Bytes(msg),
                                                                     ::Yeet::Foundation::Crypto::HashAlgorithm::Sha1);
    return ::std::string(d._buf.begin(), d._buf.end());
}

// The handshake time limit in force: process-wide, set by WebSocket setHandshakeTimeoutMs:.
::std::atomic<int64_t> g_handshake_ms{YEET_NET_WS_HANDSHAKE_TIMEOUT_MS};

// The descriptor's read/write deadlines: `ms` for both, or none when ms is 0.
void set_deadline(int fd, int which, long ms) {
    if (fd < 0) return;
    struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, which, &tv, sizeof(tv));
}
// The handshake is bounded (W-2)…
void begin_handshake(const WSTransportPtr& t) {
    if (!t) return;
    const int64_t ms = g_handshake_ms.load();
    set_deadline(t->rawFd(), SO_RCVTIMEO, (long)ms);
    set_deadline(t->rawFd(), SO_SNDTIMEO, (long)ms);
    t->_handshaking = true;
    t->_handshakeDeadline = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(ms);
}
// …and the open connection is not (W-5): a WebSocket is allowed to be quiet. The TLS
// transport's 30 s read deadline stayed on after the handshake, so a wss:// connection
// with nothing to say for 30 s had its receive return nil and report itself closed
// (measured: 31.1 s into a 34 s silence). The read deadline comes off; the write
// deadline stays, so a peer that stops reading cannot hold a sender for ever.
void end_handshake(const WSTransportPtr& t) {
    if (!t) return;
    t->_handshaking = false;
    set_deadline(t->rawFd(), SO_RCVTIMEO, 0);
    // With no read deadline, a peer that vanishes without a word (power cut, cable out)
    // would leave receive waiting for ever. TCP keepalive notices: probes start after
    // 60 s of silence, every 30 s, and three unanswered end the connection — receive
    // then returns nil. Best effort (a descriptor that is not TCP just refuses these).
    {
        int fd = t->rawFd(), on = 1, idle = 60, intvl = 30, cnt = 3;
        if (fd >= 0) {
            ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
            ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
            ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
            ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
        }
    }
    set_deadline(t->rawFd(), SO_SNDTIMEO, 30000);      // writes keep a fixed 30 s, whatever the handshake limit was
}

// Well-formed UTF-8 (RFC 3629: no overlong forms, no surrogates, nothing above U+10FFFF).
bool valid_utf8(const ::std::string& s) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    size_t n = s.size(), i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) { ++i; continue; }
        size_t len; uint32_t cp, min;
        if      ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else return false;
        if (i + len > n) return false;
        for (size_t k = 1; k < len; ++k) { if ((p[i + k] & 0xC0) != 0x80) return false; cp = (cp << 6) | (p[i + k] & 0x3F); }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

const char* WS_MAGIC = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

::std::string accept_key(const ::std::string& clientKey) {
    return ::Yeet::Foundation::Crypto::Base64Impl::encode(sha1_raw(clientKey + WS_MAGIC));
}

// opcodes
enum { OP_CONT = 0x0, OP_TEXT = 0x1, OP_BIN = 0x2, OP_CLOSE = 0x8, OP_PING = 0x9, OP_PONG = 0xA };

// Read exactly n bytes from the transport as a std::string; false on close/
// error. Loops to fill n because readSome is "up to n": one underlying read may
// return fewer than n (a TLS record boundary, or a partial TCP segment), so the
// loop is required for correct framing.
bool read_n(const WSTransportPtr& s, int64_t n, ::std::string& out) {
    out.clear();
    try {
        while ((int64_t)out.size() < n) {
            int64_t need = n - (int64_t)out.size();
            // Drain any handshake over-read first: readLine reads the socket in chunks,
            // so the bytes right after the blank line (the first frame) are already in
            // _rbuf and must be consumed before touching the socket again.
            if (s->_rpos < s->_rbuf.size()) {
                ::std::size_t avail = s->_rbuf.size() - s->_rpos;
                ::std::size_t take  = (::std::size_t)need < avail ? (::std::size_t)need : avail;
                out.append(s->_rbuf.data() + s->_rpos, take);
                s->_rpos += take;
                if (s->_rpos == s->_rbuf.size()) { s->_rbuf.clear(); s->_rpos = 0; }
                continue;
            }
            ::Yeet::Core::Bytes b = s->readSome(need);
            if (b._buf.empty()) return false;            // EOF before n bytes
            out.append((const char*)b._buf.data(), b._buf.size());
        }
        return true;
    } catch (...) { return false; }
}

// Read HTTP header lines until a blank line; returns the collected lines.
::std::vector<::std::string> read_headers(const WSTransportPtr& s) {
    ::std::vector<::std::string> lines;
    for (;;) {
        ::std::string line = s->readLine();   // a timeout or an over-long line ends the handshake (it throws)
        if (line.empty()) break;
        lines.push_back(line);
        // More headers than any real handshake has. Stopping here used to leave the rest
        // unread in the stream, to be taken for frames; the handshake has failed, so say so.
        if (lines.size() > 200)
            throw ::Yeet::Core::Exception("WebSocket handshake: more than 200 header lines");
    }
    return lines;
}

::std::string header_value(const ::std::vector<::std::string>& lines, const ::std::string& name) {
    ::std::string lname = name;
    for (auto& c : lname) c = (char)::tolower((unsigned char)c);   // a raw char from the wire may be negative: UB for tolower
    for (const auto& l : lines) {
        size_t colon = l.find(':');
        if (colon == ::std::string::npos) continue;
        ::std::string k = l.substr(0, colon);
        for (auto& c : k) c = (char)::tolower((unsigned char)c);
        // trim spaces
        size_t a = k.find_first_not_of(" \t"); size_t b = k.find_last_not_of(" \t");
        if (a != ::std::string::npos) k = k.substr(a, b - a + 1);
        if (k == lname) {
            ::std::string v = l.substr(colon + 1);
            size_t va = v.find_first_not_of(" \t");
            if (va != ::std::string::npos) v = v.substr(va);
            size_t vb = v.find_last_not_of(" \t\r");
            if (vb != ::std::string::npos) v = v.substr(0, vb + 1);
            return v;
        }
    }
    return "";
}
}  // namespace

// ---- transport line reader --------------------------------------------------
// Reads the socket in chunks into _rbuf instead of one byte per syscall. Bytes past
// the line's '\n' stay in _rbuf and are drained by read_n, so we never read past the
// blank line that ends the HTTP handshake into the frame stream.
::std::string WSTransport::readLine() {
    ::std::string line;
    for (;;) {
        // Serve from the buffer first — no syscall and no heap Bytes per byte (the old
        // reader did one recv and one allocation for every byte of every header line).
        while (_rpos < _rbuf.size()) {
            char ch = _rbuf[_rpos++];
            if (ch == '\n') {
                if (_rpos == _rbuf.size()) { _rbuf.clear(); _rpos = 0; }
                return line;                           // bytes past '\n' (if any) stay for read_n
            }
            if (ch != '\r') line += ch;
            // bound the line so a peer that never sends '\n'
            // cannot grow it without limit.
            if (line.size() > YEET_NET_WS_MAX_HANDSHAKE_LINE)
                throw ::Yeet::Core::Exception("WebSocket handshake: a header line exceeded "
                    + ::std::to_string((unsigned)YEET_NET_WS_MAX_HANDSHAKE_LINE) + " bytes");
        }
        // Buffer drained. Enforce the overall handshake deadline between refills (each
        // readSome is itself bounded by the handshake SO_RCVTIMEO set in begin_handshake).
        if (_handshaking && ::std::chrono::steady_clock::now() > _handshakeDeadline)
            throw ::Yeet::Core::Exception("WebSocket handshake: not completed within its time limit");
        ::Yeet::Core::Bytes b;
        // A read that fails or times out ends the handshake, and says so. It used to be
        // taken for the end of a line: a silent peer then cost one timeout per line
        // read, and the failure surfaced later as "not a WebSocket upgrade".
        try { b = readSome(4096); }
        catch (const ::Yeet::Core::Exception& e) { throw ::Yeet::Core::Exception("WebSocket handshake: " + e.message); }
        if (b._buf.empty()) break;                 // EOF / clean close
        _rbuf.assign(reinterpret_cast<const char*>(b._buf.data()), b._buf.size());
        _rpos = 0;
    }
    return line;
}

// ---- frame codec ------------------------------------------------------------
void WebSocketConn::_writeFrame(int opcode, const ::std::string& payload) {
    // Build the frame into a single owned buffer with ONE payload copy. The old path
    // copied the payload up to three times (into `masked`, into `frame`, then into the
    // Bytes); here the ≤14-byte header is built on the stack, the payload is copied once
    // and — for a client — masked in place. None of this touches shared state, so it is
    // done before taking the write lock; only the actual socket write is serialized.
    uint8_t hdr[14];
    ::std::size_t h = 0;
    hdr[h++] = (uint8_t)(0x80 | (opcode & 0x0F));           // FIN=1, opcode
    uint64_t len = payload.size();
    uint8_t maskBit = _isClient ? 0x80 : 0x00;
    if (len < 126) {
        hdr[h++] = (uint8_t)(maskBit | (uint8_t)len);
    } else if (len <= 0xFFFF) {
        hdr[h++] = (uint8_t)(maskBit | 126);
        hdr[h++] = (uint8_t)((len >> 8) & 0xFF);
        hdr[h++] = (uint8_t)(len & 0xFF);
    } else {
        hdr[h++] = (uint8_t)(maskBit | 127);
        for (int i = 7; i >= 0; --i) hdr[h++] = (uint8_t)((len >> (i * 8)) & 0xFF);
    }
    uint8_t m[4] = {0, 0, 0, 0};
    if (_isClient) {
        ::Yeet::Core::Bytes mk = ::Yeet::Foundation::Crypto::Random::secureBytes(4);
        m[0] = mk._buf[0]; m[1] = mk._buf[1]; m[2] = mk._buf[2]; m[3] = mk._buf[3];
        hdr[h++] = m[0]; hdr[h++] = m[1]; hdr[h++] = m[2]; hdr[h++] = m[3];
    }
    ::Yeet::Core::Bytes out(h + payload.size());
    ::std::memcpy(out._buf.data(), hdr, h);
    if (!payload.empty())
        ::std::memcpy(out._buf.data() + h, payload.data(), payload.size());   // the one payload copy
    if (_isClient)
        for (::std::size_t i = 0; i < payload.size(); ++i) out._buf[h + i] ^= m[i % 4];
    ::std::lock_guard<::std::mutex> _wlk(_write_mtx);       // ADV-§3: serialize the frame write
    _sock->writeBytes(out);
}

bool WebSocketConn::_readFrame(int& opcode, bool& fin, ::std::string& payload) {
    ::std::string hdr;
    if (!read_n(_sock, 2, hdr)) return false;
    uint8_t b0 = (uint8_t)hdr[0], b1 = (uint8_t)hdr[1];
    fin = (b0 & 0x80) != 0;
    // ADV-§3 Low: no extensions are negotiated, so the RSV1/2/3 bits must be 0
    // (RFC 6455 §5.2). A frame with any reserved bit set is a protocol error.
    if (b0 & 0x70) return false;
    opcode = b0 & 0x0F;
    bool masked = (b1 & 0x80) != 0;
    // RFC 6455 §5.1: a client MUST mask every frame and a
    // server MUST NOT. A server that silently accepts an unmasked client frame is
    // off-spec; reject the wrong direction and close the connection.
    if (!_isClient && !masked) return false;   // server: an unmasked client frame is a protocol error
    if (_isClient && masked)  return false;    // client: a masked server frame is a protocol error
    uint64_t len = b1 & 0x7F;
    if (len == 126) {
        ::std::string ext; if (!read_n(_sock, 2, ext)) return false;
        len = ((uint64_t)(uint8_t)ext[0] << 8) | (uint8_t)ext[1];
    } else if (len == 127) {
        ::std::string ext; if (!read_n(_sock, 8, ext)) return false;
        len = 0; for (int i = 0; i < 8; ++i) len = (len << 8) | (uint8_t)ext[i];
    }
    // Reject an over-cap length before allocating/reading anything. This also
    // catches a length with bit 63 set (which would otherwise cast negative and
    // be read as an empty frame), since it is far above the cap.
    if (len > (uint64_t)YEET_NET_WEBSOCKET_MAX_FRAME_BYTES) return false;
    // RFC 6455 §5.5: control frames carry ≤125 bytes and must not be fragmented.
    {
        bool isControl = (opcode & 0x08) != 0;
        if (isControl && (len > 125 || !fin)) return false;
    }
    char mask[4] = {0,0,0,0};
    if (masked) { ::std::string mk; if (!read_n(_sock, 4, mk)) return false; for (int i=0;i<4;i++) mask[i]=mk[i]; }
    payload.clear();
    if (len > 0) {
        if (!read_n(_sock, (int64_t)len, payload)) return false;
        if (masked) for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
    }
    return true;
}

// ---- send / receive ---------------------------------------------------------
void WebSocketConn::sendText(const ::std::string& s) { _writeFrame(OP_TEXT, s); }
void WebSocketConn::sendBinary(const ::Yeet::Core::Bytes& b) {
    _writeFrame(OP_BIN, ::std::string((const char*)b._buf.data(), b._buf.size()));
}
void WebSocketConn::ping() { _writeFrame(OP_PING, ""); }
// Review, W-3: close sent the close frame and left the TCP connection open
// until the object happened to be released — the peer, having been told "closed", sat
// on a live socket. Now the connection is shut down as well. shutdown(2), not a
// transport close: close is a `service` member and may be called while another thread
// is blocked in receive; shutting the socket down wakes that read safely, where
// freeing the TLS state under it would not be. The descriptor itself is released with
// the object.
void WebSocketConn::close() {
    if (_open.exchange(false, ::std::memory_order_acq_rel)) {
        try { _writeFrame(OP_CLOSE, ""); } catch (...) {}
        if (_sock && _sock->rawFd() >= 0) ::shutdown(_sock->rawFd(), SHUT_RDWR);
    }
}

// A protocol violation or a dead transport: nothing more can be read from this
// connection, so it is over on our side too.
void WebSocketConn::_fail() {
    if (_open.exchange(false, ::std::memory_order_acq_rel)) {
        if (_sock && _sock->rawFd() >= 0) ::shutdown(_sock->rawFd(), SHUT_RDWR);
    }
}

WebSocketMessagePtr WebSocketConn::receive() {
    ::std::string assembled;
    int dataOpcode = -1;     // OP_TEXT or OP_BIN while a fragmented message is being assembled; -1 between messages
    auto deliver = [&]() -> WebSocketMessagePtr {
        // A text message is UTF-8 by definition (RFC 6455 §5.6, §8.1); one that is not
        // is a protocol error, not a String to hand to the program (W-4).
        if (dataOpcode == OP_TEXT && !valid_utf8(assembled)) { _fail(); return nullptr; }
        auto m = ::std::make_shared<WebSocketMessage>();
        m->_isText = (dataOpcode == OP_TEXT);
        if (m->_isText) m->_text = ::std::move(assembled);   // assembled is dead after deliver()
        else { m->_bytes = ::Yeet::Core::Bytes(assembled.size());
               ::std::memcpy(m->_bytes._buf.data(), assembled.data(), assembled.size()); }
        return m;
    };
    for (;;) {
        int opcode; bool fin; ::std::string payload;
        if (!_readFrame(opcode, fin, payload)) { _fail(); return nullptr; }
        switch (opcode) {
            case OP_PING: _writeFrame(OP_PONG, payload); break;
            case OP_PONG: break;                                  // ignore
            case OP_CLOSE: close(); return nullptr;
            case OP_TEXT:
            case OP_BIN:
                // Review, W-4 (RFC 6455 §5.4): a new data frame while a
                // fragmented message is still open is a protocol error. It used to
                // discard what had arrived and start over, silently.
                if (dataOpcode != -1) { _fail(); return nullptr; }
                dataOpcode = opcode;
                assembled = ::std::move(payload);   // payload is re-declared each loop iteration
                if (fin) return deliver();
                break;
            case OP_CONT:
                // …and so is a continuation with nothing to continue: it was delivered
                // as a binary message.
                if (dataOpcode == -1) { _fail(); return nullptr; }
                // Bound the reassembly buffer so a stream of continuation
                // frames cannot grow memory without limit.
                if (assembled.size() + payload.size() > (size_t)YEET_NET_WEBSOCKET_MAX_MESSAGE_BYTES) { _fail(); return nullptr; }
                assembled += payload;
                if (fin) return deliver();
                break;
            default:
                // A reserved opcode (RFC 6455 §5.2: "the receiving endpoint MUST fail the
                // connection"). It was skipped, and the frames after it read as normal.
                _fail(); return nullptr;
        }
    }
}

// ---- handshakes -------------------------------------------------------------
namespace {
struct WsUrl { bool ok = false; bool secure = false; ::std::string host; int64_t port = 0; ::std::string path = "/"; };

// Parse ws://host[:port][/path] or wss://host[:port][/path].
WsUrl parse_ws_url(const ::std::string& url) {
    WsUrl r;
    // Review, W-1: the host and path go into the handshake request as text.
    // A URL carrying CR LF put lines of the caller's choosing into it — any header,
    // or a second request — exactly what Yeet.Net.HTTP refuses in a header. No control
    // character and no space belongs in a URL (RFC 3986); refuse the URL.
    for (unsigned char c : url) if (c <= 0x20 || c == 0x7F) return r;
    ::std::string u = url;
    if (u.rfind("wss://", 0) == 0)      { r.secure = true;  u = u.substr(6); r.port = 443; }
    else if (u.rfind("ws://", 0) == 0)  { r.secure = false; u = u.substr(5); r.port = 80;  }
    else return r;   // not a websocket URL

    ::std::string hostport = u;
    size_t slash = u.find('/');
    if (slash != ::std::string::npos) { hostport = u.substr(0, slash); r.path = u.substr(slash); }
    if (hostport.empty()) return r;

    r.host = hostport;
    size_t colon = hostport.find(':');
    if (colon != ::std::string::npos) {
        r.host = hostport.substr(0, colon);
        // digits only, 1..65535: stoll also took "80abc", "+80" and "-1"
        ::std::string ps = hostport.substr(colon + 1);
        if (ps.empty() || ps.size() > 5) return r;
        for (char c : ps) if (c < '0' || c > '9') return r;
        r.port = ::std::stoll(ps);
        if (r.port < 1 || r.port > 65535) return r;
    }
    r.ok = !r.host.empty();
    return r;
}

// Run the RFC 6455 client upgrade handshake over an established transport.
// Null-safety follow-up 5: the handshakes and WebSocket::connect*/accept* throw a
// ::Yeet::Core::Exception naming the failing step and return NonNull<WebSocketConn>;
// a failure is never a nil (receive's nil-on-close is the one honest absence).
WebSocketConnPtr client_handshake(const WSTransportPtr& t, const ::std::string& host, int64_t port,
                                  const ::std::string& path) {
    if (!t) throw ::Yeet::Core::Exception("WebSocket.connect: no transport");
    begin_handshake(t);
    ::Yeet::Core::Bytes keyBytes = ::Yeet::Foundation::Crypto::Random::secureBytes(16);
    ::std::string key = ::Yeet::Foundation::Crypto::Base64Impl::encode(::std::string((const char*)keyBytes._buf.data(), keyBytes._buf.size()));

    ::std::string req =
        "GET " + path + " HTTP/1.1\r\n"
        "Host: " + host + ":" + ::std::to_string(port) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: " + key + "\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    t->writeString(req);

    ::std::string statusLine = t->readLine();
    // "HTTP/1.1 101 …": the status code is the second token. The check used to be
    // "contains 101 somewhere", which "HTTP/1.1 200 OK (build 101)" satisfies.
    bool is101 = false;
    {
        size_t sp = statusLine.find(' ');
        if (statusLine.rfind("HTTP/", 0) == 0 && sp != ::std::string::npos) {
            ::std::string code = statusLine.substr(sp + 1, 3);
            is101 = (code == "101") && (statusLine.size() == sp + 4 || statusLine[sp + 4] == ' ');
        }
    }
    if (!is101)
        throw ::Yeet::Core::Exception("WebSocket.connect: the server did not accept the upgrade (status line: \"" + statusLine + "\")");
    auto headers = read_headers(t);
    if (header_value(headers, "Sec-WebSocket-Accept") != accept_key(key))
        throw ::Yeet::Core::Exception("WebSocket.connect: bad Sec-WebSocket-Accept from the server");

    end_handshake(t);
    auto c = ::std::make_shared<WebSocketConn>();
    c->_sock = t; c->_isClient = true; c->_open.store(true, ::std::memory_order_release);
    return c;
}

// Run the RFC 6455 server upgrade handshake over an established transport.
// Read phase: parse the request line and headers into a
// WebSocketRequest WITHOUT answering, so the caller can inspect path / Origin /
// headers and then accept or refuse.
WebSocketRequestPtr read_server_request(const WSTransportPtr& t) {
    if (!t) throw ::Yeet::Core::Exception("WebSocket.readRequest: no transport");
    auto req = ::std::make_shared<WebSocketRequest>();
    req->_transport = t;
    begin_handshake(t);
    ::std::string line = t->readLine();   // "GET /path HTTP/1.1"
    // Split the request line into METHOD and request-target (path). A malformed line
    // leaves them empty — accept() then rejects it as not an upgrade.
    ::std::string::size_type sp1 = line.find(' ');
    if (sp1 != ::std::string::npos) {
        req->_method = line.substr(0, sp1);
        ::std::string::size_type sp2 = line.find(' ', sp1 + 1);
        req->_path = (sp2 == ::std::string::npos) ? line.substr(sp1 + 1)
                                                  : line.substr(sp1 + 1, sp2 - sp1 - 1);
    }
    req->_headers = read_headers(t);
    return req;
}

// Back-compat: the one-shot accept path reads the request and answers it at once.
WebSocketConnPtr server_handshake(const WSTransportPtr& t) {
    return read_server_request(t)->accept();
}

// Build a client transport for a parsed URL. Socket::connect / TLSSocket::connect*
// throw SocketException on failure (with the host, port and reason); it propagates.
WSTransportPtr client_transport(const WsUrl& p, bool verify) {
    if (p.secure) {
        ::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> tls =
            verify ? ::Yeet::Net::Sockets::TLSSocket::connect(p.host, p.port)
                   : ::Yeet::Net::Sockets::TLSSocket::connectVerify(p.host, p.port, false);
        return ::std::make_shared<WSTlsTransport>(tls);
    }
    ::std::shared_ptr<::Yeet::Net::Sockets::Socket> sock = ::Yeet::Net::Sockets::Socket::connect(p.host, p.port, 5000);
    return ::std::make_shared<WSPlainTransport>(sock);
}
}  // namespace

::Yeet::Core::NonNull<WebSocketConn> WebSocket::connect(const ::std::string& url) {
    return WebSocket::connectVerify(url, true);
}

::Yeet::Core::NonNull<WebSocketConn> WebSocket::connectVerify(const ::std::string& url, bool verify) {
    WsUrl p = parse_ws_url(url);
    if (!p.ok) throw ::Yeet::Core::Exception("WebSocket.connect: not a ws:// or wss:// URL: \"" + url + "\"");
    WSTransportPtr t = client_transport(p, verify);
    return client_handshake(t, p.host, p.port, p.path);
}

// WebSocketRequest members — in the named namespace (they call
// the anonymous-namespace header_value/accept_key helpers, which are TU-visible).
::std::string WebSocketRequest::header(const ::std::string& name) const {
    return header_value(_headers, name);   // case-insensitive (see header_value)
}

::Yeet::Core::NonNull<WebSocketConn> WebSocketRequest::accept() {
    if (_answered) throw ::Yeet::Core::Exception("WebSocket.accept: the handshake was already answered");
    _answered = true;
    ::std::string upgrade = header_value(_headers, "Upgrade");
    for (auto& c : upgrade) c = (char)::tolower(c);
    ::std::string key = header_value(_headers, "Sec-WebSocket-Key");
    // Review, W-6: the opening handshake has more requirements than "says
    // websocket and has a key" (RFC 6455 §4.2.1), and a server that waives them answers
    // 101 to requests no WebSocket client sends: a POST, a draft-protocol version, a
    // request with no Connection: Upgrade, a key that is not a key.
    ::std::string connection = header_value(_headers, "Connection");
    for (auto& c : connection) c = (char)::tolower((unsigned char)c);
    ::std::string version = header_value(_headers, "Sec-WebSocket-Version");
    auto reject = [&](const char* status, const char* extraHeader, const ::std::string& why) {
        try { _transport->writeString(::std::string("HTTP/1.1 ") + status + "\r\n" + extraHeader + "Connection: close\r\n\r\n"); } catch (...) {}
        if (_transport->rawFd() >= 0) ::shutdown(_transport->rawFd(), SHUT_RDWR);   // "Connection: close" (W-3)
        throw ::Yeet::Core::Exception("WebSocket.accept: " + why);
    };
    if (upgrade.find("websocket") == ::std::string::npos || key.empty())
        reject("400 Bad Request", "", "the request is not a WebSocket upgrade (no Upgrade: websocket / Sec-WebSocket-Key)");
    if (_method != "GET")
        reject("400 Bad Request", "", "a WebSocket upgrade is a GET (the request was a " + _method.substr(0, 16) + ")");
    if (connection.find("upgrade") == ::std::string::npos)
        reject("400 Bad Request", "", "the request has no Connection: Upgrade header");
    // The key is 16 random bytes in base64: 24 characters, the last two '='.
    {
        bool okKey = key.size() == 24 && key[22] == '=' && key[23] == '=';
        for (size_t i = 0; okKey && i < 22; ++i) {
            unsigned char c = (unsigned char)key[i];
            okKey = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
        }
        if (!okKey) reject("400 Bad Request", "", "Sec-WebSocket-Key is not 16 bytes of base64");
    }
    // The only version this speaks. RFC 6455 §4.4: answer 426 and say which one.
    if (version != "13")
        reject("426 Upgrade Required", "Sec-WebSocket-Version: 13\r\n",
               "unsupported Sec-WebSocket-Version \"" + version.substr(0, 16) + "\" (this speaks 13)");
    ::std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept_key(key) + "\r\n\r\n";
    _transport->writeString(resp);
    end_handshake(_transport);

    auto c = ::std::make_shared<WebSocketConn>();
    c->_sock = _transport; c->_isClient = false; c->_open.store(true, ::std::memory_order_release);
    return c;
}

void WebSocketRequest::refuse() {
    if (_answered) return;
    _answered = true;
    try { _transport->writeString("HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n"); } catch (...) {}
    // W-3: the reply said "Connection: close" and the doc says "and close"; the
    // connection stayed open until the request object was released.
    if (_transport->rawFd() >= 0) ::shutdown(_transport->rawFd(), SHUT_RDWR);
}

::Yeet::Core::NonNull<WebSocketConn> WebSocket::accept(::std::shared_ptr<::Yeet::Net::Sockets::Socket> sock) {
    if (!sock) throw ::Yeet::Core::Exception("WebSocket.accept: the socket is nil");
    return server_handshake(::std::make_shared<WSPlainTransport>(sock));
}

::Yeet::Core::NonNull<WebSocketConn> WebSocket::acceptSecure(::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> sock) {
    if (!sock) throw ::Yeet::Core::Exception("WebSocket.acceptSecure: the socket is nil");
    return server_handshake(::std::make_shared<WSTlsTransport>(sock));
}

::Yeet::Core::NonNull<WebSocketRequest> WebSocket::readRequest(::std::shared_ptr<::Yeet::Net::Sockets::Socket> sock) {
    if (!sock) throw ::Yeet::Core::Exception("WebSocket.readRequest: the socket is nil");
    return read_server_request(::std::make_shared<WSPlainTransport>(sock));
}

::Yeet::Core::NonNull<WebSocketRequest> WebSocket::readRequestSecure(::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> sock) {
    if (!sock) throw ::Yeet::Core::Exception("WebSocket.readRequestSecure: the socket is nil");
    return read_server_request(::std::make_shared<WSTlsTransport>(sock));
}

void WebSocket::setHandshakeTimeoutMs(int64_t ms) {
    if (ms < 1 || ms > 3600000)
        throw ::Yeet::Core::Exception("WebSocket.setHandshakeTimeoutMs: must be between 1 and 3600000 ms (got " + ::std::to_string(ms) + ")");
    g_handshake_ms.store(ms);
}

::std::string _ws_accept_key(const ::std::string& clientKey) { return accept_key(clientKey); }

}  // namespace Yeet::Net::WebSocket
