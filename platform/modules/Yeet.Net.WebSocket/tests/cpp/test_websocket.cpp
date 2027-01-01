// test_websocket.cpp — PROTO-1 RFC 6455 ws:// client + server.

#include <catch2/catch_all.hpp>
#include "yeet_net_websocket.h"
#include "yeet_net_sockets.h"

#include <thread>
#include <chrono>
#include <string>
#include <vector>

#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/pem.h>
#include <openssl/evp.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;
using namespace ::Yeet::Net::WebSocket;

// Audit (gate flake): bind port 0 and read it back — see Sockets' test_outbound_buffer.cpp.

// PROTO-4 helpers: a throwaway self-signed cert (CN=localhost) + key as PEM
// files, and the bound port of an ephemeral listener. Mirrors test_tls.cpp.
static void ws_make_self_signed(const char* certPath, const char* keyPath) {
    EVP_PKEY* pkey = EVP_RSA_gen(2048);
    REQUIRE(pkey != nullptr);
    X509* x = X509_new();
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), 0);
    X509_gmtime_adj(X509_getm_notAfter(x), 60 * 60 * 24);
    X509_set_pubkey(x, pkey);
    X509_NAME* name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
    X509_set_issuer_name(x, name);
    X509_sign(x, pkey, EVP_sha256());
    FILE* kf = fopen(keyPath, "wb");
    PEM_write_PrivateKey(kf, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    fclose(kf);
    FILE* cf = fopen(certPath, "wb");
    PEM_write_X509(cf, x);
    fclose(cf);
    X509_free(x);
    EVP_PKEY_free(pkey);
}

static int ws_bound_port(const std::shared_ptr<Socket>& listener) {
    sockaddr_in sin{};
    socklen_t len = sizeof(sin);
    getsockname(listener->rawFd(), reinterpret_cast<sockaddr*>(&sin), &len);
    return ntohs(sin.sin_port);
}

TEST_CASE("accept-key matches the RFC 6455 vector", "[ws]") {
    // RFC 6455 §1.3: key "dGhlIHNhbXBsZSBub25jZQ==" -> "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
    REQUIRE(_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST_CASE("ws:// handshake + text/binary/ping echo over loopback", "[ws]") {
    auto listener = Socket::listenOnHost("127.0.0.1", 0);
    REQUIRE(listener != nullptr);
    const int64_t PORT = listener->localPort();

    std::thread srv([&] {
        auto tcp = listener->acceptTimeoutMs(4000);
        if (!tcp) return;
        auto ws = WebSocket::accept(tcp);
        if (!ws) return;
        // Echo each message back; receive() transparently answers the client's ping.
        for (;;) {
            auto m = ws->receive();
            if (!m) break;                      // client closed
            if (m->isText()) ws->sendText("echo:" + m->text());
            else             ws->sendBinary(m->bytes());
        }
        ws->close();
    });

    auto client = WebSocket::connect("ws://127.0.0.1:" + std::to_string(PORT) + "/chat");
    REQUIRE(client != nullptr);
    REQUIRE(client->get_isOpen());

    // ping first (server must auto-pong and skip it), then a text message
    client->ping();
    client->sendText("hello");
    auto r1 = client->receive();
    REQUIRE(r1 != nullptr);
    REQUIRE(r1->isText());
    REQUIRE(r1->text() == "echo:hello");

    // a 200-byte text message exercises the 16-bit length path + masking
    std::string big(200, 'x');
    client->sendText(big);
    auto r2 = client->receive();
    REQUIRE(r2 != nullptr);
    REQUIRE(r2->text() == "echo:" + big);

    // binary, large enough (>64 KiB) to exercise the 64-bit length path
    Bytes payload(70000);
    for (size_t i = 0; i < payload._buf.size(); ++i) payload._buf[i] = (uint8_t)(i & 0xFF);
    client->sendBinary(payload);
    auto r3 = client->receive();
    REQUIRE(r3 != nullptr);
    REQUIRE(r3->isBinary());
    REQUIRE(r3->bytes()._buf.size() == 70000);
    REQUIRE(r3->bytes()._buf[12345] == (uint8_t)(12345 & 0xFF));

    client->close();
    srv.join();
    listener->close();
}

// Null-safety follow-up 5: connect*/accept* are NonNull<WebSocketConn> and THROW on
// failure — the socket layer's SocketException for a refused TCP connect, a Core
// Exception naming the step for a bad URL or a rejected upgrade.
TEST_CASE("connect to a closed port throws the socket layer's refusal", "[ws]") {
    STATIC_REQUIRE(std::is_same_v<decltype(WebSocket::connect("")), ::Yeet::Core::NonNull<WebSocketConn>>);
    REQUIRE_THROWS_AS(WebSocket::connect("ws://127.0.0.1:1/"), ::Yeet::Net::Sockets::SocketException);
    REQUIRE_THROWS_WITH(WebSocket::connect("ws://127.0.0.1:1/"), Catch::Matchers::ContainsSubstring("127.0.0.1:1"));
}

TEST_CASE("non-websocket URL schemes are rejected (thrown) without connecting", "[ws]") {
    REQUIRE_THROWS_WITH(WebSocket::connect("http://example.com/"),                 // wrong scheme
                        Catch::Matchers::ContainsSubstring("not a ws:// or wss:// URL"));
    REQUIRE_THROWS_WITH(WebSocket::connect("wss://"), Catch::Matchers::ContainsSubstring("not a ws:// or wss:// URL"));   // empty host
    REQUIRE_THROWS_AS(WebSocket::connect("ws://"), ::Yeet::Core::Exception);
}

TEST_CASE("wss:// handshake + text/binary echo over loopback (PROTO-4)", "[ws][wss]") {
    const char* CERT = "/tmp/yeet_ws_cert.pem";
    const char* KEY  = "/tmp/yeet_ws_key.pem";
    ws_make_self_signed(CERT, KEY);

    auto listener = Socket::listenOnPort(0);
    REQUIRE(listener != nullptr);
    int port = ws_bound_port(listener);
    REQUIRE(port > 0);

    auto ctx = TLSContext::serverWithCertFile(CERT, KEY);
    REQUIRE(ctx != nullptr);

    std::thread srv([&] {
        try {
            auto tls = TLSSocket::acceptOn(listener, ctx);     // TLS handshake
            auto ws  = WebSocket::acceptSecure(tls);            // WS upgrade over TLS
            if (!ws) return;
            for (;;) {
                auto m = ws->receive();                         // ping answered internally
                if (!m) break;                                  // client closed
                if (m->isText()) ws->sendText(m->text());       // echo text
                else             ws->sendBinary(m->bytes());    // echo binary
            }
        } catch (...) { /* keep the worker from terminating the process */ }
    });

    auto c = WebSocket::connectVerify("wss://127.0.0.1:" + std::to_string(port) + "/chat",
                                      /*verify=*/false);        // self-signed: skip verification
    REQUIRE(c != nullptr);
    REQUIRE(c->get_isOpen());

    // text round-trip
    c->sendText("hello wss");
    auto t = c->receive();
    REQUIRE(t != nullptr);
    REQUIRE(t->isText());
    REQUIRE(t->text() == "hello wss");

    // large binary round-trip: 50000 bytes spans several TLS records, so the
    // receive side must loop SSL_read to reassemble the frame. This is the case
    // the read_n loop fix exists for.
    Bytes big(50000);
    for (size_t i = 0; i < big._buf.size(); ++i) big._buf[i] = (uint8_t)((i * 31 + 7) & 0xFF);
    c->sendBinary(big);
    auto r = c->receive();
    REQUIRE(r != nullptr);
    REQUIRE(r->isBinary());
    REQUIRE(r->bytes().count() == 50000);
    REQUIRE(r->bytes()._buf == big._buf);

    c->close();
    srv.join();
    listener->close();
}

// ═══ Review ═══

namespace {
const std::string kUpgrade =
    "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";

int raw_client(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    REQUIRE(::connect(fd, (sockaddr*)&a, sizeof(a)) == 0);
    timeval tv{2, 0}; ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}
// Read from a raw client until the blank line that ends an HTTP response head.
std::string raw_read_head(int fd) {
    std::string out; char b[1024];
    while (out.find("\r\n\r\n") == std::string::npos) { ssize_t n = ::recv(fd, b, sizeof(b), 0); if (n <= 0) break; out.append(b, (size_t)n); }
    return out;
}
// A client frame: first byte as given, masked with an all-zero key (so the payload reads as written).
std::string client_frame(int b0, const std::string& payload) {
    std::string f; f.push_back((char)b0); f.push_back((char)(0x80 | payload.size()));
    f.append("\0\0\0\0", 4); f += payload; return f;
}
// A server-side connection whose raw client has sent `bytes` and then finished sending.
struct ServedConn {
    int client = -1; std::shared_ptr<WebSocketConn> conn;
    ServedConn(const std::shared_ptr<Socket>& listener, const std::string& bytes) {
        client = raw_client(ws_bound_port(listener));
        ::send(client, kUpgrade.data(), kUpgrade.size(), 0);
        conn = WebSocket::accept(listener->accept().shared()).shared();
        raw_read_head(client);
        ::send(client, bytes.data(), bytes.size(), 0);
        ::shutdown(client, SHUT_WR);
    }
    ~ServedConn() { if (client >= 0) ::close(client); }
};
struct HandshakeLimit {                 // a short handshake limit for one test, then the default again
    explicit HandshakeLimit(int64_t ms) { WebSocket::setHandshakeTimeoutMs(ms); }
    ~HandshakeLimit() { WebSocket::setHandshakeTimeoutMs(30000); }
};
}  // namespace

TEST_CASE("W-1 — a URL with a control character or a space is refused before connecting", "[ws][review]") {
    auto listener = Socket::listenOnPort(0);
    std::string base = "ws://127.0.0.1:" + std::to_string(ws_bound_port(listener.shared()));
    // CR LF in the path put lines of the caller's choosing into the handshake request.
    REQUIRE_THROWS(WebSocket::connect(base + "/chat HTTP/1.1\r\nX-Injected: yes\r\nX-Rest:"));
    REQUIRE_THROWS(WebSocket::connect(base + "/a b"));
    REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1\r\nX: y:" + std::to_string(ws_bound_port(listener.shared())) + "/"));
    REQUIRE(listener->acceptTimeoutMs(200) == nullptr);          // nothing ever connected
    // and a port is digits, 1 to 65535
    REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1:80abc/"));
    REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1:0/"));
    REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1:70000/"));
    REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1:-1/"));
}

TEST_CASE("W-2 — a silent peer cannot hold a plain ws:// handshake past its time limit", "[ws][review]") {
    HandshakeLimit limit(300);
    REQUIRE_THROWS_AS(WebSocket::setHandshakeTimeoutMs(0), Exception);
    {   // client: the server accepts the TCP connection and never answers
        auto listener = Socket::listenOnPort(0);
        auto t0 = std::chrono::steady_clock::now();
        REQUIRE_THROWS(WebSocket::connect("ws://127.0.0.1:" + std::to_string(ws_bound_port(listener.shared())) + "/"));
        REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));     // it was: for ever
    }
    {   // server: the client connects and never sends a request
        auto listener = Socket::listenOnPort(0);
        int c = raw_client(ws_bound_port(listener.shared()));
        auto t0 = std::chrono::steady_clock::now();
        REQUIRE_THROWS(WebSocket::accept(listener->accept().shared()));
        REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
        ::close(c);
    }
    {   // server: a client that drips one byte at a time, each inside the per-read limit
        auto listener = Socket::listenOnPort(0);
        int c = raw_client(ws_bound_port(listener.shared()));
        std::thread drip([c] { for (int i = 0; i < 40; ++i) { if (::send(c, "G", 1, MSG_NOSIGNAL) <= 0) break; std::this_thread::sleep_for(std::chrono::milliseconds(100)); } });
        auto t0 = std::chrono::steady_clock::now();
        REQUIRE_THROWS(WebSocket::accept(listener->accept().shared()));
        REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));     // the limit is on the handshake, not on each read
        drip.join();
        ::close(c);
    }
}

TEST_CASE("W-3 — close and refuse end the TCP connection, not just the conversation", "[ws][review]") {
    auto listener = Socket::listenOnPort(0);
    {   // refuse: 403, then the connection is gone
        int c = raw_client(ws_bound_port(listener.shared()));
        ::send(c, kUpgrade.data(), kUpgrade.size(), 0);
        auto req = WebSocket::readRequest(listener->accept().shared());
        req->refuse();
        REQUIRE(raw_read_head(c).rfind("HTTP/1.1 403", 0) == 0);
        char b; REQUIRE(::recv(c, &b, 1, 0) == 0);                // EOF, while `req` is still alive
        ::close(c);
    }
    {   // close: a close frame, then the connection is gone
        ServedConn s(listener.shared(), "");
        s.conn->close();
        char b[2]; REQUIRE(::recv(s.client, b, 2, MSG_WAITALL) == 2);
        REQUIRE(((unsigned char)b[0] & 0x0F) == 0x8);              // opcode: close
        REQUIRE(::recv(s.client, b, 1, 0) == 0);                   // EOF, while the connection object is still alive
        REQUIRE_FALSE(s.conn->get_isOpen());
        REQUIRE_NOTHROW(s.conn->close());                          // idempotent
    }
}

TEST_CASE("W-4 — frames a peer must not send fail the connection instead of being delivered", "[ws][review]") {
    auto listener = Socket::listenOnPort(0);
    {   // control: a well-formed fragmented text message is delivered whole
        ServedConn s(listener.shared(), client_frame(0x01, "frag-") + client_frame(0x80, "mented"));
        auto m = s.conn->receive();
        REQUIRE(m != nullptr);
        REQUIRE(m->text() == "frag-mented");
    }
    struct Case { const char* what; std::string bytes; };
    const Case cases[] = {
        {"a continuation with nothing to continue",      client_frame(0x80, "orphan")},
        {"a reserved opcode",                             client_frame(0x83, "zzz") + client_frame(0x81, "after")},
        {"a new data frame inside a fragmented message",  client_frame(0x01, "first-") + client_frame(0x81, "second")},
        {"text that is not UTF-8",                        client_frame(0x81, std::string("\xff\xfe\xc0", 3))},
        {"an overlong UTF-8 encoding",                    client_frame(0x81, std::string("\xc0\xaf", 2))},
        {"a UTF-16 surrogate encoded as UTF-8",           client_frame(0x81, std::string("\xed\xa0\x80", 3))},
    };
    for (const auto& c : cases) {
        INFO(c.what);
        ServedConn s(listener.shared(), c.bytes);
        REQUIRE(s.conn->receive() == nullptr);
        REQUIRE_FALSE(s.conn->get_isOpen());
    }
    {   // and real UTF-8, of every length, still arrives
        const std::string text = "plain \xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80";
        ServedConn s(listener.shared(), client_frame(0x81, text));
        auto m = s.conn->receive();
        REQUIRE(m != nullptr);
        REQUIRE(m->text() == text);
    }
}

TEST_CASE("W-5 — an open connection may be quiet for longer than the handshake limit", "[ws][review]") {
    HandshakeLimit limit(300);
    auto listener = Socket::listenOnPort(0);
    int port = ws_bound_port(listener.shared());
    std::thread server([&] {
        try {
            auto conn = WebSocket::accept(listener->accept().shared());
            std::this_thread::sleep_for(std::chrono::milliseconds(900));   // three times the limit, in silence
            conn->sendText("still here");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        } catch (...) {}
    });
    auto c = WebSocket::connect("ws://127.0.0.1:" + std::to_string(port) + "/");
    auto m = c->receive();
    REQUIRE(m != nullptr);                                         // was nil over wss:// after 30 s of silence
    REQUIRE(m->text() == "still here");
    server.join();
}

TEST_CASE("W-6 — the server answers 101 only to a real WebSocket upgrade", "[ws][review]") {
    auto listener = Socket::listenOnPort(0);
    const std::string k = "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";
    struct Case { const char* what; std::string req; const char* status; };
    std::string many = "GET /x HTTP/1.1\r\nHost: h\r\n";
    for (int i = 0; i < 250; ++i) many += "X-" + std::to_string(i) + ": v\r\n";
    many += "Upgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n";
    const Case cases[] = {
        {"a POST",                   "POST /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n", "400"},
        {"version 8",                "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 8\r\n\r\n", "426"},
        {"no version",               "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "\r\n", "426"},
        {"no Connection: Upgrade",   "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n", "400"},
        {"a key that is not a key",  "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: x\r\nSec-WebSocket-Version: 13\r\n\r\n", "400"},
    };
    for (const auto& c : cases) {
        INFO(c.what);
        int fd = raw_client(ws_bound_port(listener.shared()));
        ::send(fd, c.req.data(), c.req.size(), 0);
        REQUIRE_THROWS(WebSocket::accept(listener->accept().shared()));
        std::string reply = raw_read_head(fd);
        REQUIRE(reply.rfind(std::string("HTTP/1.1 ") + c.status, 0) == 0);
        if (std::string(c.status) == "426") REQUIRE(reply.find("Sec-WebSocket-Version: 13") != std::string::npos);
        char b; REQUIRE(::recv(fd, &b, 1, 0) == 0);                // and the connection is closed
        ::close(fd);
    }
    {   // more header lines than any handshake has: refused, nothing answered as an upgrade
        int fd = raw_client(ws_bound_port(listener.shared()));
        ::send(fd, many.data(), many.size(), 0);
        REQUIRE_THROWS(WebSocket::accept(listener->accept().shared()));
        ::close(fd);
    }
    {   // what real clients send still works: mixed-case header values, "keep-alive, Upgrade"
        std::string req = "GET /x HTTP/1.1\r\nHost: h\r\nupgrade: WebSocket\r\nconnection: keep-alive, Upgrade\r\n" + k + "sec-websocket-version: 13\r\n\r\n";
        int fd = raw_client(ws_bound_port(listener.shared()));
        ::send(fd, req.data(), req.size(), 0);
        auto conn = WebSocket::accept(listener->accept().shared());
        REQUIRE(raw_read_head(fd).rfind("HTTP/1.1 101", 0) == 0);
        ::close(fd);
    }
}
