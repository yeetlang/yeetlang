// test_net_review_20261204.cpp — regression tests for the adversarial review
// of Yeet.Net.Sockets and Yeet.Foundation.TLS (the adversarial review,
// "Sockets and TLS": N-1 … N-5).

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"
#include "yeet_foundation_tls.h"
#include "yeet_foundation_crypto.h"
#include "yeet_foundation_eventloop.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Net::Sockets;
using namespace ::Yeet::Foundation::Crypto;
using ::Yeet::Foundation::TLS::TLSStream;
using ::Yeet::Foundation::TLS::TLSException;

namespace {
std::string pem_of(X509* x) {
    BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_X509(b, x);
    char* d = nullptr; long n = BIO_get_mem_data(b, &d);
    std::string s(d, (size_t)n); BIO_free(b); return s;
}
std::string pem_of(EVP_PKEY* k) {
    BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_PrivateKey(b, k, nullptr, nullptr, 0, nullptr, nullptr);
    char* d = nullptr; long n = BIO_get_mem_data(b, &d);
    std::string s(d, (size_t)n); BIO_free(b); return s;
}
// A certificate for `cn` (with subjectAltName `san`, if given), signed by issuer/issuerKey,
// or self-signed when those are null.
X509* make_cert(const char* cn, const char* san, bool ca, EVP_PKEY* key, X509* issuer, EVP_PKEY* issuerKey) {
    X509* x = X509_new();
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), ca ? 1 : 2);
    X509_gmtime_adj(X509_getm_notBefore(x), -300);
    X509_gmtime_adj(X509_getm_notAfter(x), 86400);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC, (const unsigned char*)cn, -1, -1, 0);
    X509_set_issuer_name(x, X509_get_subject_name(issuer ? issuer : x));
    X509_set_pubkey(x, key);
    X509V3_CTX c; X509V3_set_ctx(&c, issuer ? issuer : x, x, nullptr, nullptr, 0);
    X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &c, NID_basic_constraints, ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
    X509_add_ext(x, e, -1); X509_EXTENSION_free(e);
    if (san) { e = X509V3_EXT_conf_nid(nullptr, &c, NID_subject_alt_name, san); X509_add_ext(x, e, -1); X509_EXTENSION_free(e); }
    X509_sign(x, issuerKey ? issuerKey : key, EVP_sha256());
    return x;
}

// A private CA installed as this process's "system" trust store (SSL_CERT_FILE), and
// leaf certificates issued by it.
struct TestCA {
    EVP_PKEY* key = nullptr; X509* cert = nullptr; std::string file;
    TestCA() {
        key = EVP_EC_gen("P-256"); cert = make_cert("Yeet Test CA", nullptr, true, key, nullptr, nullptr);
        file = "/tmp/yeet_net_review_ca_" + std::to_string(::getpid()) + ".pem";
        { std::ofstream o(file); o << pem_of(cert); }
        ::setenv("SSL_CERT_FILE", file.c_str(), 1);
    }
    ~TestCA() { ::unsetenv("SSL_CERT_FILE"); ::unlink(file.c_str()); X509_free(cert); EVP_PKEY_free(key); ERR_clear_error(); }
    // A server context presenting a certificate this CA issued for `cn` / `san`.
    NonNull<TLSContext> serverFor(const char* cn, const char* san) {
        EVP_PKEY* k = EVP_EC_gen("P-256"); X509* leaf = make_cert(cn, san, false, k, cert, key);
        auto ctx = TLSContext::serverWithCertificate(Certificate::fromPEM(pem_of(leaf)), KeyPair::fromPrivatePEM(pem_of(k)));
        X509_free(leaf); EVP_PKEY_free(k);
        return ctx;
    }
};

// Accept one TLS client on `listener`, send "hello", close. Swallows a failed handshake
// (the client refusing the certificate is the point of some tests).
std::thread serve_once(std::shared_ptr<Socket> listener, std::shared_ptr<TLSContext> ctx) {
    return std::thread([listener, ctx] {
        try { auto c = TLSSocket::acceptOn(listener, ctx); c->writeString("hello"); c->close(); } catch (...) {}
    });
}
}  // namespace

// ── N-1: verifying means checking WHO the certificate is for ─────────────────────

TEST_CASE("N-1 — a verifying client connecting by IP refuses a valid certificate issued to someone else", "[net][tls][review]") {
    TestCA ca;
    auto listener = Socket::listenOnPort(0);
    int port = (int)listener->localPort();
    auto ctx = ca.serverFor("other.example", "DNS:other.example");

    // By name (control: the name check has always been there)…
    { auto srv = serve_once(listener.shared(), ctx.shared());
      REQUIRE_THROWS_AS(TLSSocket::connect("localhost", port), SocketException);
      srv.join(); }
    // …and by address: the chain is valid, the certificate is not for 127.0.0.1.
    { auto srv = serve_once(listener.shared(), ctx.shared());
      REQUIRE_THROWS_AS(TLSSocket::connect("127.0.0.1", port), SocketException);
      srv.join(); }
}

TEST_CASE("N-1 — a certificate that names the IP address verifies when connecting by that address", "[net][tls][review]") {
    TestCA ca;
    auto listener = Socket::listenOnPort(0);
    int port = (int)listener->localPort();
    auto ctx = ca.serverFor("server", "IP:127.0.0.1");
    auto srv = serve_once(listener.shared(), ctx.shared());
    auto c = TLSSocket::connect("127.0.0.1", port);
    Bytes b = c->readBytes(5);
    REQUIRE(std::string(b._buf.begin(), b._buf.end()) == "hello");
    c->close();
    srv.join();
}

TEST_CASE("N-1 — a certificate that names the host verifies when connecting by that name", "[net][tls][review]") {
    TestCA ca;
    auto listener = Socket::listenOnPort(0);
    int port = (int)listener->localPort();
    auto ctx = ca.serverFor("localhost", "DNS:localhost");
    auto srv = serve_once(listener.shared(), ctx.shared());
    auto c = TLSSocket::connect("localhost", port);
    REQUIRE(c->readBytes(5).get_length() == 5);
    c->close();
    srv.join();
}

TEST_CASE("N-1 — verification with no host to verify against is refused, and the descriptor is left alone", "[net][tls][review]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    try { TLSStream::upgradeFd(sv[0], "", true); FAIL("expected a throw"); }
    catch (const TLSException& e) { REQUIRE(std::string(e.what()).find("verification needs the host") != std::string::npos); }
    REQUIRE(::fcntl(sv[0], F_GETFD) != -1);          // still open: the caller's to close
    ::close(sv[0]); ::close(sv[1]);
}

// ── N-2: more than 1024 descriptors ──────────────────────────────────────────────

TEST_CASE("N-2 — connect-with-timeout and acceptTimeoutMs: work above descriptor 1023", "[net][review]") {
    struct rlimit rl{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &rl) == 0);
    if (rl.rlim_cur < 2048) {
        rl.rlim_cur = (rl.rlim_max == RLIM_INFINITY || rl.rlim_max >= 2048) ? 2048 : rl.rlim_max;
        ::setrlimit(RLIMIT_NOFILE, &rl);
    }
    std::vector<int> held;
    for (int i = 0; i < 1100; ++i) { int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC); if (fd < 0) break; held.push_back(fd); }
    auto release = [&] { for (int fd : held) ::close(fd); held.clear(); };
    if (held.empty() || held.back() < 1024) { release(); SUCCEED("this environment does not allow more than 1024 descriptors"); return; }

    auto listener = Socket::listenOnPort(0);                 // a descriptor above 1023
    REQUIRE(listener->rawFd() > 1023);
    REQUIRE(listener->acceptTimeoutMs(50) == nullptr);       // nothing pending: nil, and no abort
    auto client = Socket::connect("127.0.0.1", listener->localPort(), 2000);
    REQUIRE(client->rawFd() > 1023);
    auto served = listener->acceptTimeoutMs(2000);
    REQUIRE(served != nullptr);
    client->writeString("x");
    REQUIRE(served->readBytes(1).get_length() == 1);
    client->close(); served->close(); listener->close();
    release();
}

TEST_CASE("N-2 — a connect timeout still times out, and says so", "[net][review]") {
    // 10.255.255.1 is unroutable from a test machine: the SYN goes unanswered.
    auto t0 = std::chrono::steady_clock::now();
    try { Socket::connect("10.255.255.1", 9, 300); SUCCEED("the address answered (a network that routes it)"); }
    catch (const SocketException& e) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        REQUIRE(ms < 5000);
        // either the timeout, or an immediate "network unreachable" on a machine with no route
        REQUIRE(std::string(e.what()).find("10.255.255.1:9") != std::string::npos);
    }
}

// ── N-3: a closed TLS socket ─────────────────────────────────────────────────────

TEST_CASE("N-3 — reading or writing a closed TLS socket throws", "[net][tls][review]") {
    auto key = KeyPair::generateEC("P-256");
    auto ctx = TLSContext::serverWithCertificate(Certificate::selfSignedWith(key, "localhost", 1), key);
    auto listener = Socket::listenOnPort(0);
    auto srv = serve_once(listener.shared(), ctx.shared());
    auto c = TLSSocket::connectVerify("localhost", listener->localPort(), false);
    REQUIRE(c->readBytes(5).get_length() == 5);
    c->close();
    srv.join();
    REQUIRE_THROWS_AS(c->writeString("lost"), SocketException);     // was a silent no-op
    REQUIRE_THROWS_AS(c->readBytes(4), SocketException);            // returned 0 bytes of the 4 asked for
    REQUIRE_THROWS_AS(c->readSome(4), SocketException);             // "empty" means the PEER finished
    REQUIRE_NOTHROW(c->close());                                    // close stays idempotent
}

// ── N-4: a stream cut without a TLS close is not a clean end ──────────────────────

TEST_CASE("N-4 — a connection dropped without close_notify is an error, not an end of stream", "[net][tls][review]") {
    auto key = KeyPair::generateEC("P-256");
    auto ctx = TLSContext::serverWithCertificate(Certificate::selfSignedWith(key, "localhost", 1), key);
    auto listener = Socket::listenOnPort(0);
    std::thread srv([&] {
        try {
            auto c = TLSSocket::acceptOn(listener.shared(), ctx.shared());
            c->writeString("partial");
            ::shutdown(c->_stream->_fd, SHUT_RDWR);                 // the TCP connection goes; no TLS close is sent
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        } catch (...) {}
    });
    auto c = TLSSocket::connectVerify("localhost", listener->localPort(), false);
    Bytes first = c->readSome(100);
    REQUIRE(std::string(first._buf.begin(), first._buf.end()) == "partial");
    REQUIRE_THROWS_AS(c->readSome(100), SocketException);
    srv.join();
}

// ── UDP bounds ───────────────────────────────────────────────────────────────────

TEST_CASE("Review — UDP: a port out of range is reported as the port; a huge receive size is not allocated", "[net][udp][review]") {
    auto u = UDPSocket::boundToHost("127.0.0.1", 0);
    try { u->sendBytes(Bytes(std::string("x")), "127.0.0.1", 70000); FAIL("expected a throw"); }
    catch (const SocketException& e) { REQUIRE(std::string(e.what()).find("port out of range") != std::string::npos); }
    REQUIRE_THROWS_AS(UDPSocket::boundToHost("127.0.0.1", -1), SocketException);
    u->sendBytes(Bytes(std::string("ping")), "127.0.0.1", u->localPort());
    u->setReceiveTimeoutMs(2000);
    Datagram d = u->receiveMax((int64_t)1 << 40);            // was a terabyte allocation
    REQUIRE(d.bytes.get_length() == 4);
}

// ═══ Second pass: M-1, M-2 ══════════════════════════════════════════

TEST_CASE("M-1 — a passphrase-protected key file is refused at once, never prompted for", "[net][tls][review]") {
    std::string certPath = "/tmp/yeet_net_review_cert_" + std::to_string(::getpid()) + ".pem";
    std::string keyPath  = "/tmp/yeet_net_review_key_"  + std::to_string(::getpid()) + ".pem";
    auto kp = KeyPair::generateEC("P-256");
    { std::ofstream o(certPath); o << Certificate::selfSignedWith(kp, "localhost", 1)->get_pem(); }
    EVP_PKEY* k = EVP_EC_gen("P-256");
    FILE* f = ::fopen(keyPath.c_str(), "wb");
    REQUIRE(f != nullptr);
    REQUIRE(PEM_write_PrivateKey(f, k, EVP_aes_256_cbc(), (unsigned char*)"secret", 6, nullptr, nullptr) == 1);
    ::fclose(f); EVP_PKEY_free(k);

    // Run from a terminal, the unfixed call waits here for someone to type the passphrase.
    auto t0 = std::chrono::steady_clock::now();
    try { TLSContext::serverWithCertFile(certPath, keyPath); FAIL("expected a throw"); }
    catch (const SocketException& e) { REQUIRE(std::string(e.what()).find("encrypted with a passphrase") != std::string::npos); }
    REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    REQUIRE(ERR_peek_error() == 0);
    ::unlink(certPath.c_str()); ::unlink(keyPath.c_str());
}

TEST_CASE("M-2 — a watched listener with no descriptors left sheds the connection and does not spin", "[net][review]") {
    using ::Yeet::Foundation::EventLoop::EventLoop;
    struct rlimit saved{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &saved) == 0);
    struct rlimit low = saved; low.rlim_cur = 256;            // keep the exhaustion below small and quick
    if (saved.rlim_cur > 256) ::setrlimit(RLIMIT_NOFILE, &low);

    auto listener = Socket::listenOnPort(0);
    int port = (int)listener->localPort();
    int accepted = 0;
    listener->onConnection([&](std::shared_ptr<Socket>) { ++accepted; });
    auto raw_client = [&] {                                   // a client socket, not yet connected
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        return fd;
    };
    auto dial = [&](int fd) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        return ::connect(fd, (sockaddr*)&a, sizeof(a));
    };
    int c1 = raw_client(), c2 = raw_client();
    REQUIRE((c1 >= 0 && c2 >= 0));

    std::vector<int> held;                                    // every descriptor the process may have
    for (;;) { int fd = ::open("/dev/null", O_RDONLY); if (fd < 0) break; held.push_back(fd); if (held.size() > 4096) break; }
    REQUIRE(dial(c1) == 0);                                   // the kernel completes it; accept() cannot

    long passes = 0;
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(400)) { EventLoop::shared().runOnce(100); ++passes; }
    for (int fd : held) ::close(fd);
    ::setrlimit(RLIMIT_NOFILE, &saved);

    CHECK(passes < 200);                                      // it was 600,000+: one redispatch after another
    CHECK(accepted == 0);                                     // the connection was shed, not handed to the handler…
    struct timeval tv{2, 0}; ::setsockopt(c1, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char b; ssize_t n = ::recv(c1, &b, 1, 0);
    CHECK(n <= 0);                                            // …and the peer was told (EOF or reset), not left hanging
    if (n < 0) CHECK(errno != EAGAIN);

    // With descriptors to spare again, the listener accepts as before.
    REQUIRE(dial(c2) == 0);
    for (int i = 0; i < 40 && accepted == 0; ++i) EventLoop::shared().runOnce(50);
    CHECK(accepted == 1);
    ::close(c1); ::close(c2);
    listener->close();
}

// ── The TLS handshake time limit is the server's to set ──────────────────────────

TEST_CASE("acceptOn:context:handshakeTimeoutMs: bounds how long a silent client holds the accept", "[net][tls][review]") {
    auto key = KeyPair::generateEC("P-256");
    auto ctx = TLSContext::serverWithCertificate(Certificate::selfSignedWith(key, "localhost", 1), key);
    auto listener = Socket::listenOnPort(0);
    REQUIRE_THROWS_AS(TLSSocket::acceptOnWithTimeout(listener.shared(), ctx.shared(), 0), SocketException);
    REQUIRE_THROWS_AS(TLSSocket::acceptOnWithTimeout(listener.shared(), ctx.shared(), -5), SocketException);

    auto silent = Socket::connect("127.0.0.1", listener->localPort());   // connects, then says nothing
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS_AS(TLSSocket::acceptOnWithTimeout(listener.shared(), ctx.shared(), 300), SocketException);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(ms >= 250);
    REQUIRE(ms < 5000);                                             // it was 30 s, whatever the server wanted
    silent->close();

    // A real client still gets through, and the established connection is not on the
    // handshake's short leash: a read that waits longer than 300 ms succeeds.
    std::thread client([&] {
        try {
            auto c = TLSSocket::connectVerify("localhost", listener->localPort(), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            c->writeString("late");
            c->close();
        } catch (...) {}
    });
    auto served = TLSSocket::acceptOnWithTimeout(listener.shared(), ctx.shared(), 300);
    Bytes b = served->readBytes(4);
    REQUIRE(std::string(b._buf.begin(), b._buf.end()) == "late");
    served->close();
    client.join();
}

// ── S-1: an onClose: handler that throws is called once ─────────────────────────

TEST_CASE("S-1 — a socket whose onClose: handler throws is told once, not on every loop pass", "[net][review]") {
    using ::Yeet::Foundation::EventLoop::EventLoop;
    auto listener = Socket::listenOnPort(0);
    auto client = Socket::connect("127.0.0.1", listener->localPort());
    auto served = listener->accept();
    int calls = 0;
    served->onReadable([](Bytes) {});
    served->onClose([&] { ++calls; throw Exception("a bug in the handler"); });
    client->close();                                              // the peer goes away
    long passes = 0;
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(300)) { EventLoop::shared().runOnce(100); ++passes; }
    CHECK(calls == 1);                                            // it was once per pass: 39,164 in 300 ms
    CHECK(passes < 200);
    served->close(); listener->close();
}

// ── The TLS read/write deadline is a default with an override ────────────────────

TEST_CASE("TLSSocket setReadTimeoutMs: — a short limit raises early, no limit waits out a long silence", "[net][tls][review]") {
    auto key = KeyPair::generateEC("P-256");
    auto ctx = TLSContext::serverWithCertificate(Certificate::selfSignedWith(key, "localhost", 1), key);
    auto listener = Socket::listenOnPort(0);
    std::thread server([&] {
        try {
            auto c = TLSSocket::acceptOn(listener.shared(), ctx.shared());
            std::this_thread::sleep_for(std::chrono::milliseconds(900));    // silence
            c->writeString("late");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            c->close();
        } catch (...) {}
    });
    auto c = TLSSocket::connectVerify("localhost", listener->localPort(), false);
    REQUIRE_THROWS_AS(c->setReadTimeoutMs(-1), SocketException);
    REQUIRE_THROWS_AS(c->setWriteTimeoutMs(-1), SocketException);

    c->setReadTimeoutMs(200);                                     // shorter than the silence
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS_AS(c->readSome(4), SocketException);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(ms >= 150);
    REQUIRE(ms < 800);

    c->setReadTimeoutMs(0);                                       // no limit: wait for it
    c->setWriteTimeoutMs(5000);
    Bytes b = c->readBytes(4);
    REQUIRE(std::string(b._buf.begin(), b._buf.end()) == "late");
    c->close();
    REQUIRE_THROWS_AS(c->setReadTimeoutMs(1000), SocketException); // closed
    server.join();
}

// ── B-9, in this module: a timeout past ~292 years
//    overflowed the deadline into the past, so "wait as long as it takes" timed out at once ──
#include <climits>
TEST_CASE("B-9: acceptTimeoutMs: and connect:port:timeoutMs: with a huge timeout wait", "[net][review-20261206]") {
    using ::Yeet::Net::Sockets::Socket;
    auto listener = Socket::listenOnHost("127.0.0.1", 0);
    const int64_t port = listener->localPort();
    for (int64_t timeout : { (int64_t)INT64_MAX, (int64_t)10000000000000LL }) {
        std::thread client([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            auto c = Socket::connect("127.0.0.1", port, timeout);   // was: "timed out after … ms" when the connect did not finish at once
        });
        const auto t0 = std::chrono::steady_clock::now();
        auto got = listener->acceptTimeoutMs(timeout);
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        client.join();
        CHECK(got != nullptr);                    // was nil, at once
        CHECK(waited >= 100);
    }
    CHECK(listener->acceptTimeoutMs(-5) == nullptr);              // negative is still "do not wait"
    CHECK(listener->acceptTimeoutMs(0) == nullptr);
}
