// Second pass — Yeet.Net.WebSocket and Yeet.Foundation.EventLoop.
#include "yeet_net_websocket.h"
#include "yeet_net_sockets.h"
#include "yeet_foundation_eventloop.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
using namespace Yeet::Net::WebSocket;
using namespace Yeet::Net::Sockets;
using Yeet::Foundation::EventLoop::EventLoop;
using Yeet::Foundation::EventLoop::IoInterest;

static int raw_connect(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    ::connect(fd, (sockaddr*)&a, sizeof(a));
    timeval tv{2, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}
static std::string head(int fd) { std::string out; char b[1024]; while (out.find("\r\n\r\n") == std::string::npos) { ssize_t n = ::recv(fd, b, sizeof(b), 0); if (n <= 0) break; out.append(b, (size_t)n); } return out; }

int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "upgrade") {
        std::cout << "== upgrade requests a server should not accept\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        struct Case { const char* what; std::string req; };
        const std::string k = "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";
        std::string many = "GET /x HTTP/1.1\r\nHost: h\r\n"; for (int i = 0; i < 250; ++i) many += "X-" + std::to_string(i) + ": v\r\n"; many += "Upgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n";
        Case cases[] = {
            {"a POST", "POST /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n"},
            {"Sec-WebSocket-Version: 8 (not 13)", "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "Sec-WebSocket-Version: 8\r\n\r\n"},
            {"no Sec-WebSocket-Version at all", "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" + k + "\r\n"},
            {"no Connection: Upgrade", "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n" + k + "Sec-WebSocket-Version: 13\r\n\r\n"},
            {"a key that is not 16 bytes of base64", "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: x\r\nSec-WebSocket-Version: 13\r\n\r\n"},
            {"250 headers before the upgrade headers", many},
        };
        for (auto& c : cases) {
            int fd = raw_connect(port); ::send(fd, c.req.data(), c.req.size(), 0);
            std::string out;
            try { auto conn = WebSocket::accept(listener->accept().shared()); out = "ACCEPTED: " + head(fd).substr(0, 32); }
            catch (std::exception& e) { out = "refused: " + head(fd).substr(0, 24); }
            for (auto& ch : out) if (ch == '\r' || ch == '\n') ch = ' ';
            std::cout << "   " << c.what << " -> " << out << "\n";
            ::close(fd);
        }
    }
    if (which == "stale") {
        std::cout << "== EventLoop: an event for a descriptor that was closed, and its number reused, earlier in the same pass\n";
        EventLoop& loop = EventLoop::shared();
        int a[2], b[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, a); socketpair(AF_UNIX, SOCK_STREAM, 0, b);
        int newcomer_events = -1; int fresh = -1; int keep[2] = {-1, -1};
        // B: readable and hung up (its peer wrote, then closed). A: readable. Both ready before the pass.
        loop.addFd(b[0], (uint32_t)IoInterest::Read | (uint32_t)IoInterest::Hangup, [&](uint32_t) { std::cout << "   (B's own handler ran)\n"; }, false);
        loop.addFd(a[0], (uint32_t)IoInterest::Read, [&](uint32_t) {
            char x[8]; (void)!::read(a[0], x, sizeof x);
            loop.removeFd(b[0]); ::close(b[0]);                       // A's handler closes B properly…
            socketpair(AF_UNIX, SOCK_STREAM, 0, keep);                 // …and a brand-new, healthy connection gets B's number
            fresh = keep[0];
            loop.addFd(fresh, (uint32_t)IoInterest::Read | (uint32_t)IoInterest::Hangup, [&](uint32_t ev) { newcomer_events = (int)ev; }, false);
        }, false);
        (void)!::write(a[1], "x", 1);                                  // A becomes ready first
        (void)!::write(b[1], "y", 1); ::close(b[1]);                   // then B: data + hangup
        int old = b[0];
        loop.runOnce(200);
        std::cout << "   B was fd " << old << "; the new connection is fd " << fresh << (fresh == old ? " (the same number)" : "") << "\n";
        if (newcomer_events < 0) std::cout << "   the new connection's handler was not called: correct, nothing has happened on it\n";
        else std::cout << "   the new connection's handler WAS CALLED with events " << newcomer_events
                       << ((newcomer_events & (int)IoInterest::Hangup) ? " (including Hangup: \"your peer is gone\")" : "") << " — B's leftover event, delivered to a connection nothing has happened on\n";
    }
    return 0;
}
