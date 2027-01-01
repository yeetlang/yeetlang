// test_tls_error_queue.cpp — regression test for C-2.
//
// OpenSSL keeps a per-thread error queue, and SSL_get_error consults it. A failed call
// elsewhere on the thread (a JWT that does not verify, a PEM that does not parse) used to
// leave entries queued, and the next TLSStream read then reported a clean close as
// "TLS protocol error". TLSStream now clears the queue before each SSL I/O call, so the
// test dirties the queue directly as well as through Crypto.

#include <catch2/catch_all.hpp>

#include "yeet_foundation_tls.h"
#include "yeet_foundation_crypto.h"

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>

#include <string>
#include <thread>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

using namespace Yeet::Foundation;

namespace {

int listen_loopback(int& port) {
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    REQUIRE(::bind(s, (sockaddr*)&a, sizeof a) == 0);
    REQUIRE(::listen(s, 4) == 0);
    socklen_t l = sizeof a;
    REQUIRE(::getsockname(s, (sockaddr*)&a, &l) == 0);
    port = ntohs(a.sin_port);
    return s;
}

// One-shot TLS server: handshake, send "hi", then a clean close_notify.
void serve_once(int ls, std::string certPem, std::string keyPem) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    BIO* b = BIO_new_mem_buf(certPem.data(), (int)certPem.size());
    X509* x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
    BIO_free(b);
    b = BIO_new_mem_buf(keyPem.data(), (int)keyPem.size());
    EVP_PKEY* k = PEM_read_bio_PrivateKey(b, nullptr, nullptr, nullptr);
    BIO_free(b);
    SSL_CTX_use_certificate(ctx, x);
    SSL_CTX_use_PrivateKey(ctx, k);
    timeval tv{5, 0};
    ::setsockopt(ls, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);   // never wait forever for a client
    int c = ::accept(ls, nullptr, nullptr);
    if (c >= 0) {
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        SSL* ssl = SSL_new(ctx);
        SSL_set_fd(ssl, c);
        if (SSL_accept(ssl) == 1) {
            SSL_write(ssl, "hi", 2);
            SSL_shutdown(ssl);                 // our close_notify
            char buf[8];
            SSL_read(ssl, buf, sizeof buf);    // wait for the client's
        }
        SSL_free(ssl);
        ::close(c);
    }
    X509_free(x);
    EVP_PKEY_free(k);
    SSL_CTX_free(ctx);
}

// Connects, reads the greeting, runs `dirty` (which leaves the queue in some state),
// then reads again: the server has closed cleanly, so that read must be an empty EOF.
template <typename F>
void expect_clean_eof_after(F dirty) {
    auto kp = Crypto::KeyPair::generateEC("P-256");
    auto cert = Crypto::Certificate::selfSignedWith(kp, "localhost", 1);
    int port = 0;
    int ls = listen_loopback(port);
    std::thread th(serve_once, ls, cert->get_pem(), kp->privatePEM());

    auto s = TLS::TLSStream::connectVerify("127.0.0.1", port, false);
    auto first = s->readSome(2);
    REQUIRE(first.toString() == "hi");
    dirty();
    Yeet::Core::Bytes next;
    REQUIRE_NOTHROW(next = s->readSome(16));
    REQUIRE(next._buf.empty());                // clean close_notify, not a "protocol error"
    s->close();
    th.join();
    ::close(ls);
}

}  // namespace

TEST_CASE("C-2 — a clean close reads as EOF with an untouched error queue", "[tls][audit]") {
    expect_clean_eof_after([] {});
}

TEST_CASE("C-2 — a failed Crypto call does not turn a clean close into a protocol error", "[tls][audit]") {
    expect_clean_eof_after([] {
        REQUIRE(Crypto::JWT::verifyRS256("eyJhbGciOiJSUzI1NiJ9.e30.AAAA",
                    "-----BEGIN PUBLIC KEY-----\nnope\n-----END PUBLIC KEY-----\n") == false);
    });
}

TEST_CASE("C-2 — stale entries from any OpenSSL user are cleared before the read", "[tls][audit]") {
    expect_clean_eof_after([] {
        // Dirty the queue directly, as code outside this platform might.
        BIO* b = BIO_new_mem_buf("garbage", 7);
        EVP_PKEY* k = PEM_read_bio_PUBKEY(b, nullptr, nullptr, nullptr);
        BIO_free(b);
        REQUIRE(k == nullptr);
        REQUIRE(ERR_peek_error() != 0);
    });
}
