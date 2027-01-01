// test_tls.cpp — C++ unit tests for NET-5 TLS (yeet_net_sockets.h)
//
// Fully hermetic: a self-signed certificate is generated in-process, a TLS server
// runs on a worker thread, and a TLS client connects to it over loopback.
//
// Watch points:
//   - client + server complete a handshake and exchange application data;
//   - a client that verifies certificates REJECTS the self-signed server (the
//     whole point of TLS), while verify=false accepts it.

#include <catch2/catch_all.hpp>

// Global-scope system + OpenSSL headers so getsockname()/SSL helpers resolve in
// the global namespace (net.h re-includes the socket headers inside namespace Yeet,
// which is a no-op here once the include guards are set).
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/pem.h>
#include <openssl/evp.h>

#include "yeet_net_sockets.h"

#include <thread>
#include <chrono>
#include <string>
#include <cstdio>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

static std::string bytes_text(const Bytes& b) {
    return std::string(b._buf.begin(), b._buf.end());
}

// Create a throwaway self-signed cert (CN=localhost) + key as PEM files.
static void make_self_signed(const char* certPath, const char* keyPath) {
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

static int bound_port(const std::shared_ptr<Socket>& listener) {
    sockaddr_in sin{};
    socklen_t len = sizeof(sin);
    getsockname(listener->rawFd(), reinterpret_cast<sockaddr*>(&sin), &len);
    return ntohs(sin.sin_port);
}

TEST_CASE("TLS client and server exchange application data", "[net][tls]") {
    const char* CERT = "/tmp/yeet_tls_cert.pem";
    const char* KEY  = "/tmp/yeet_tls_key.pem";
    make_self_signed(CERT, KEY);

    auto listener = Socket::listenOnPort(0);
    REQUIRE(listener);
    int port = bound_port(listener);
    REQUIRE(port > 0);

    auto ctx = TLSContext::serverWithCertFile(CERT, KEY);

    std::string server_saw;
    std::thread server([&] {
        try {
            auto s = TLSSocket::acceptOn(listener, ctx);
            Bytes req = s->readSome(64);   // audit #13: "up to n" — the peer sends a short message, not 64 bytes
            server_saw = bytes_text(req);
            s->writeString("hello-" + server_saw);
            s->close();
        } catch (...) { /* keep the worker from terminating the process */ }
    });

    auto c = TLSSocket::connectVerify("127.0.0.1", port, /*verify=*/false);
    REQUIRE(c);
    REQUIRE(c->rawFd() >= 0);
    c->writeString("world");
    Bytes resp = c->readSome(128);   // audit #13: "up to n" — server replies with a short message then closes
    c->close();
    server.join();

    REQUIRE(server_saw == "world");
    REQUIRE(bytes_text(resp) == "hello-world");
}

// TLSSocket::readSome sized its read buffer by the caller's declared
// n, so a peer that announced a huge length committed that much memory before the first
// SSL_read, and readBytes was quadratic. It now reads in fixed 64 KiB chunks. This test
// drives a body larger than one chunk (proving the chunked loop reassembles it) and a
// readBytes whose declared size the peer never delivers (proving it ends in a clean throw
// rather than blocking on a pre-sized buffer).
TEST_CASE("TLS readBytes streams a multi-chunk body and does not trust the declared length", "[net][tls]") {
    const char* CERT = "/tmp/yeet_tls_cert3.pem";
    const char* KEY  = "/tmp/yeet_tls_key3.pem";
    make_self_signed(CERT, KEY);

    auto listener = Socket::listenOnPort(0);
    REQUIRE(listener);
    int port = bound_port(listener);
    REQUIRE(port > 0);
    auto ctx = TLSContext::serverWithCertFile(CERT, KEY);

    const size_t BODY = 1u << 20;   // 1 MiB — 16+ TLS records, many 64 KiB chunks
    bool exact_ok = false, short_threw = false;
    std::thread server([&] {
        try {
            auto s = TLSSocket::acceptOn(listener, ctx);
            Bytes got = s->readBytes((int64_t)BODY);         // must reassemble across records
            exact_ok = (got._buf.size() == BODY && got._buf.front() == 'A' && got._buf.back() == 'A');
            // Now ask for far more than the peer will send; the peer closes, so this must
            // THROW "closed during read" — not block, not pre-allocate the declared size.
            try { Bytes none = s->readBytes((int64_t)(256u << 20)); }
            catch (const SocketException&) { short_threw = true; }
            s->close();
        } catch (...) { }
    });

    auto c = TLSSocket::connectVerify("127.0.0.1", port, /*verify=*/false);
    REQUIRE(c);
    std::string body(BODY, 'A');
    c->writeString(body);
    // give the server time to consume the 1 MiB and then hit the short read, then close
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    c->close();
    server.join();

    REQUIRE(exact_ok);
    REQUIRE(short_threw);
}

TEST_CASE("TLS client rejects an untrusted (self-signed) certificate", "[net][tls]") {
    const char* CERT = "/tmp/yeet_tls_cert2.pem";
    const char* KEY  = "/tmp/yeet_tls_key2.pem";
    make_self_signed(CERT, KEY);

    auto listener = Socket::listenOnPort(0);
    REQUIRE(listener);
    int port = bound_port(listener);
    auto ctx = TLSContext::serverWithCertFile(CERT, KEY);

    std::thread server([&] {
        try { auto s = TLSSocket::acceptOn(listener, ctx); s->close(); }
        catch (...) { /* handshake aborts when the client rejects the cert */ }
    });

    // verify=true: the self-signed cert is not in the system trust store -> throw.
    REQUIRE_THROWS_AS(TLSSocket::connectVerify("127.0.0.1", port, true), SocketException);
    server.join();
}
