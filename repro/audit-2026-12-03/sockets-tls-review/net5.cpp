// Adversarial pass — Yeet.Net.Sockets and Yeet.Foundation.TLS.
#include "yeet_net_sockets.h"
#include "yeet_foundation_tls.h"
#include "yeet_foundation_crypto.h"
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <iostream>
#include <fstream>
#include <thread>
#include <vector>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/resource.h>
using namespace Yeet::Net::Sockets;
using namespace Yeet::Foundation::Crypto;
namespace TLS = Yeet::Foundation::TLS;

static std::string pem_of(X509* x) { BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_X509(b, x); char* d; long n = BIO_get_mem_data(b, &d); std::string s(d, (size_t)n); BIO_free(b); return s; }
static std::string pem_of(EVP_PKEY* k) { BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_PrivateKey(b, k, nullptr, nullptr, 0, nullptr, nullptr); char* d; long n = BIO_get_mem_data(b, &d); std::string s(d, (size_t)n); BIO_free(b); return s; }
static X509* make_cert(const char* cn, const char* san, bool ca, EVP_PKEY* key, X509* issuer, EVP_PKEY* issuerKey) {
    X509* x = X509_new(); X509_set_version(x, 2); ASN1_INTEGER_set(X509_get_serialNumber(x), ca ? 1 : 2);
    X509_gmtime_adj(X509_getm_notBefore(x), -300); X509_gmtime_adj(X509_getm_notAfter(x), 86400);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC, (const unsigned char*)cn, -1, -1, 0);
    X509_set_issuer_name(x, X509_get_subject_name(issuer ? issuer : x)); X509_set_pubkey(x, key);
    X509V3_CTX c; X509V3_set_ctx(&c, issuer ? issuer : x, x, nullptr, nullptr, 0);
    X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &c, NID_basic_constraints, ca ? "critical,CA:TRUE" : "critical,CA:FALSE"); X509_add_ext(x, e, -1); X509_EXTENSION_free(e);
    if (san) { e = X509V3_EXT_conf_nid(nullptr, &c, NID_subject_alt_name, san); X509_add_ext(x, e, -1); X509_EXTENSION_free(e); }
    X509_sign(x, issuerKey ? issuerKey : key, EVP_sha256());
    return x;
}
template <class F> static void guarded(const char* what, F f) {
    std::cout << "   " << what << ": " << std::flush;
    pid_t pid = fork();
    if (pid == 0) { try { f(); } catch (std::exception& e) { std::cout << "threw: " << e.what() << "\n" << std::flush; } _exit(0); }
    int st = 0; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) std::cout << "CRASHED with signal " << WTERMSIG(st) << "\n";
}

int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "ipverify") {
        std::cout << "== a verifying TLS client, connecting by IP address, shown a valid certificate for SOMEONE ELSE\n";
        EVP_PKEY* caKey = EVP_EC_gen("P-256"); X509* ca = make_cert("Test CA", nullptr, true, caKey, nullptr, nullptr);
        EVP_PKEY* leafKey = EVP_EC_gen("P-256"); X509* leaf = make_cert("other.example", "DNS:other.example", false, leafKey, ca, caKey);
        std::string caFile = "/tmp/yeet_r5_ca.pem"; { std::ofstream o(caFile); o << pem_of(ca); }
        setenv("SSL_CERT_FILE", caFile.c_str(), 1);            // the "system" trust store for this process
        auto ctx = TLSContext::serverWithCertificate(Certificate::fromPEM(pem_of(leaf)), KeyPair::fromPrivatePEM(pem_of(leafKey)));
        auto listener = Socket::listenOnPort(0);
        int port = (int)listener->localPort();
        std::thread srv([&]{ for (int i = 0; i < 2; ++i) { try { auto c = TLSSocket::acceptOn(listener, ctx); c->writeString("hello"); c->close(); } catch (...) {} } });
        for (const char* host : {"localhost", "127.0.0.1"}) {
            try { auto c = TLSSocket::connect(host, port); auto b = c->readSome(5);
                  std::cout << "   connect:\"" << host << "\" (certificate is for other.example) -> ACCEPTED, read \"" << b.toString() << "\"\n"; c->close(); }
            catch (std::exception& e) { std::cout << "   connect:\"" << host << "\" -> refused: " << std::string(e.what()).substr(0, 110) << "\n"; }
        }
        srv.join(); unlink(caFile.c_str());
    }
    if (which == "fdset") {
        std::cout << "== a connect with a timeout, and acceptTimeoutMs:, in a process holding more than 1024 descriptors\n";
        struct rlimit rl{4096, 4096}; setrlimit(RLIMIT_NOFILE, &rl);
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        std::vector<int> held; for (int i = 0; i < 1100; ++i) held.push_back(open("/dev/null", O_RDONLY));
        std::cout << "   (highest descriptor now " << held.back() << "; FD_SETSIZE is " << FD_SETSIZE << ")\n";
        guarded("Socket connect:port:timeoutMs:", [&]{ auto s = Socket::connect("127.0.0.1", port, 2000); std::cout << "connected, fd " << s->rawFd() << "\n" << std::flush; });
        guarded("acceptTimeoutMs: on a listener opened after them", [&]{ auto l2 = Socket::listenOnPort(0); auto c = l2->acceptTimeoutMs(200); std::cout << (c ? "accepted" : "nil (nothing arrived)") << ", listener fd " << l2->rawFd() << "\n" << std::flush; });
    }
    if (which == "closed") {
        std::cout << "== reading and writing a TLS stream after close\n";
        auto t = std::make_shared<TLS::TLSStream>();
        try { t->writeString("important"); std::cout << "   TLSStream writeString: on a closed stream -> returned normally (nothing was sent)\n"; } catch (std::exception& e) { std::cout << "   writeString -> threw: " << e.what() << "\n"; }
        try { auto b = t->readBytes(10); std::cout << "   TLSStream readBytes:10 on a closed stream -> returned " << b.get_length() << " bytes, no error\n"; } catch (std::exception& e) { std::cout << "   readBytes -> threw: " << e.what() << "\n"; }
        auto s = std::make_shared<TLSSocket>();
        try { s->writeString("important"); std::cout << "   TLSSocket writeString: on a closed socket -> returned normally\n"; } catch (std::exception& e) { std::cout << "   TLSSocket writeString -> threw: " << e.what() << "\n"; }
        try { auto b = s->readBytes(10); std::cout << "   TLSSocket readBytes:10 on a closed socket -> returned " << b.get_length() << " bytes, no error\n"; } catch (std::exception& e) { std::cout << "   TLSSocket readBytes -> threw: " << e.what() << "\n"; }
    }
    if (which == "truncate") {
        std::cout << "== a TLS peer that drops the TCP connection without close_notify\n";
        auto key = KeyPair::generateEC("P-256"); auto cert = Certificate::selfSignedWith(key, "localhost", 1);
        auto ctx = TLSContext::serverWithCertificate(cert, key);
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        std::thread srv([&]{ try { auto c = TLSSocket::acceptOn(listener, ctx); c->writeString("partial"); int fd = c->_stream->_fd; ::shutdown(fd, SHUT_RDWR); std::this_thread::sleep_for(std::chrono::milliseconds(300)); } catch (...) {} });
        try { auto c = TLSSocket::connectVerify("localhost", port, false);
              auto a = c->readSome(100); std::cout << "   first read -> \"" << a.toString() << "\"\n";
              auto b = c->readSome(100); std::cout << "   second read -> " << b.get_length() << " bytes: reported as a CLEAN end of stream\n"; }
        catch (std::exception& e) { std::cout << "   second read -> threw: " << e.what() << "\n"; }
        srv.join();
    }
    return 0;
}
