// Second pass — Yeet.Net.Sockets and Yeet.Foundation.TLS.
#include "yeet_net_sockets.h"
#include "yeet_foundation_tls.h"
#include "yeet_foundation_crypto.h"
#include "yeet_foundation_eventloop.h"
#include <openssl/pem.h>
#include <openssl/evp.h>
#include <iostream>
#include <fstream>
#include <chrono>
#include <vector>
#include <unistd.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
using namespace Yeet::Net::Sockets;
using namespace Yeet::Foundation::Crypto;
using Yeet::Foundation::EventLoop::EventLoop;
using Clock = std::chrono::steady_clock;

int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "emfile") {
        std::cout << "== a watched listener when the process has no descriptors left for the connection\n";
        auto listener = Socket::listenOnPort(0);
        int port = (int)listener->localPort();
        int accepted = 0;
        listener->onConnection([&](std::shared_ptr<Socket>) { ++accepted; });
        // a raw client socket, made BEFORE the limit is lowered
        int cfd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        // use up every descriptor, then connect: the kernel completes the handshake, accept() cannot
        std::vector<int> held; for (;;) { int fd = ::open("/dev/null", O_RDONLY); if (fd < 0) break; held.push_back(fd); if (held.size() > 100000) break; }
        ::connect(cfd, (sockaddr*)&a, sizeof(a));
        auto t0 = Clock::now(); long passes = 0;
        struct rusage r0, r1; getrusage(RUSAGE_SELF, &r0);
        while (Clock::now() - t0 < std::chrono::milliseconds(500)) { EventLoop::shared().runOnce(100); ++passes; }
        getrusage(RUSAGE_SELF, &r1);
        double cpu = (r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) + (r1.ru_utime.tv_usec - r0.ru_utime.tv_usec) / 1e6
                   + (r1.ru_stime.tv_sec - r0.ru_stime.tv_sec) + (r1.ru_stime.tv_usec - r0.ru_stime.tv_usec) / 1e6;
        for (int fd : held) ::close(fd);
        std::cout << "   in 500 ms, with a 100 ms wait per pass: " << passes << " loop passes, " << cpu << " s of CPU, " << accepted << " connection(s) accepted\n";
        std::cout << "   (an idle loop makes about 5 passes and uses no CPU)\n";
        long more = 0; t0 = Clock::now();
        while (Clock::now() - t0 < std::chrono::milliseconds(300)) { EventLoop::shared().runOnce(100); ++more; }
        std::cout << "   after descriptors are freed: " << accepted << " connection(s) accepted, " << more << " passes in the next 300 ms\n";
        std::cout << std::flush; _exit(0);
    }
    if (which == "passphrase") {
        // An encrypted private key file handed to TLSContext serverWithCertFile:keyFile:
        EVP_PKEY* k = EVP_EC_gen("P-256");
        auto kp = KeyPair::generateEC("P-256");
        auto cert = Certificate::selfSignedWith(kp, "localhost", 1);
        { std::ofstream o("/tmp/yeet_r6_cert.pem"); o << cert->get_pem(); }
        FILE* f = fopen("/tmp/yeet_r6_key.pem", "wb");
        PEM_write_PrivateKey(f, k, EVP_aes_256_cbc(), (unsigned char*)"secret", 6, nullptr, nullptr); fclose(f);
        std::cout << "   loading an ENCRYPTED key file: " << std::flush;
        auto t0 = Clock::now();
        try { TLSContext::serverWithCertFile("/tmp/yeet_r6_cert.pem", "/tmp/yeet_r6_key.pem"); std::cout << "loaded?!\n"; }
        catch (std::exception& e) { std::cout << "threw after " << std::chrono::duration<double>(Clock::now() - t0).count() << " s: " << std::string(e.what()).substr(0, 100) << "\n"; }
    }
    return 0;
}
