// Adversarial pass — Yeet.Net.WebSocket and Yeet.Foundation.EventLoop.
#include "yeet_net_websocket.h"
#include "yeet_net_sockets.h"
#include "yeet_foundation_eventloop.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <netinet/in.h>
#include <arpa/inet.h>
using namespace Yeet::Net::WebSocket;
using namespace Yeet::Net::Sockets;
using Yeet::Foundation::EventLoop::EventLoop;
using Yeet::Foundation::EventLoop::IoInterest;
using Clock = std::chrono::steady_clock;

static int raw_connect(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    ::connect(fd, (sockaddr*)&a, sizeof(a)); return fd;
}
static std::string raw_read(int fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    std::string out; char b[4096]; for (;;) { ssize_t n = ::recv(fd, b, sizeof(b), 0); if (n <= 0) break; out.append(b, (size_t)n); if (out.find("\r\n\r\n") != std::string::npos) break; }
    return out;
}
// Run f in a child with a time limit; report a hang instead of hanging.
template <class F> static void limited(const char* what, int secs, F f) {
    std::cout << "   " << what << ": " << std::flush;
    pid_t pid = fork();
    if (pid == 0) { alarm((unsigned)secs); try { f(); } catch (std::exception& e) { std::cout << "threw: " << std::string(e.what()).substr(0, 90) << "\n" << std::flush; } _exit(0); }
    int st = 0; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM) std::cout << "STILL BLOCKED after " << secs << " s (killed)\n";
    else if (WIFSIGNALED(st)) std::cout << "CRASHED with signal " << WTERMSIG(st) << "\n";
}

int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "inject") {
        std::cout << "== a ws:// URL carrying CR LF in its path\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        std::string got;
        std::thread srv([&]{ auto c = listener->acceptTimeoutMs(1500); if (!c) return; c->setReadTimeoutMs(1500); try { for (;;) { std::string l = c->readLine(); if (l.empty()) break; got += "      | " + l + "\n"; } } catch (...) {} c->close(); });
        try { WebSocket::connect("ws://127.0.0.1:" + std::to_string(port) + "/chat HTTP/1.1\r\nX-Injected: yes\r\nCookie: admin=1\r\nX-Rest:"); } catch (std::exception& e) { std::cout << "   connect threw: " << std::string(e.what()).substr(0, 60) << "…\n"; }
        srv.join();
        std::cout << (got.empty() ? "   the server received nothing (no connection was made)\n" : "   the server received these request lines:\n" + got);
    }
    if (which == "silent") {
        std::cout << "== plain ws://, the other side connects and then says nothing\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        limited("client: WebSocket connect: to a server that never answers", 40, [&]{ WebSocket::connect("ws://127.0.0.1:" + std::to_string(port) + "/"); std::cout << "connected?\n"; });
        auto l2 = Socket::listenOnPort(0); int p2 = (int)l2->localPort();
        int c = raw_connect(p2);
        limited("server: WebSocket accept: on a client that never sends a request", 40, [&]{ auto s = l2->accept(); WebSocket::accept(s.shared()); std::cout << "accepted?\n"; });
        ::close(c);
    }
    if (which == "close") {
        std::cout << "== after close / refuse, is the TCP connection actually closed?\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        int c = raw_connect(port);
        std::string req = "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
        ::send(c, req.data(), req.size(), 0);
        auto r = WebSocket::readRequest(listener->accept().shared());
        r->refuse();
        std::string resp = raw_read(c, 500);
        char b; timeval tv{1, 0}; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ssize_t n = ::recv(c, &b, 1, 0);
        std::cout << "   refuse: the client got \"" << resp.substr(0, 22) << "…\"; then " << (n == 0 ? "the connection closed" : "the connection is STILL OPEN a second later (the doc says: reply 403 and close)") << "\n";
        ::close(c);
        int c2 = raw_connect(port); ::send(c2, req.data(), req.size(), 0);
        auto conn = WebSocket::accept(listener->accept().shared());
        raw_read(c2, 500);
        conn->close();
        setsockopt(c2, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char buf[16]; ssize_t n1 = ::recv(c2, buf, 2, 0); ssize_t n2 = ::recv(c2, buf, 1, 0);
        std::cout << "   conn close: the client got a " << (n1 == 2 ? "close frame" : "?") << "; then " << (n2 == 0 ? "the connection closed" : "the connection is STILL OPEN a second later") << " (isOpen says " << conn->get_isOpen() << ")\n";
        ::close(c2);
    }
    if (which == "frames") {
        std::cout << "== frames a peer must not send\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        std::string req = "GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
        auto frame = [](int b0, const std::string& p) { std::string f; f.push_back((char)b0); f.push_back((char)(0x80 | p.size())); f.append("\0\0\0\0", 4); f += p; return f; };   // masked with a zero key
        struct Case { const char* what; std::string bytes; };
        Case cases[] = {
            {"a continuation frame with nothing to continue", frame(0x80, "orphan")},
            {"a frame with a reserved opcode (0x3)", frame(0x83, "zzz") + frame(0x81, "after")},
            {"a new text frame in the middle of a fragmented message", frame(0x01, "first-") + frame(0x81, "second")},
            {"text that is not UTF-8", frame(0x81, std::string("\xff\xfe\xc0", 3))},
        };
        for (auto& cs : cases) {
            int c = raw_connect(port); ::send(c, req.data(), req.size(), 0);
            auto conn = WebSocket::accept(listener->accept().shared());
            raw_read(c, 300);
            ::send(c, cs.bytes.data(), cs.bytes.size(), 0); ::shutdown(c, SHUT_WR);
            auto m = conn->receive();
            std::cout << "   " << cs.what << " -> " << (m ? std::string("DELIVERED as a ") + (m->isText() ? "text" : "binary") + " message of " + std::to_string(m->isText() ? m->text().size() : (size_t)m->bytes().get_length()) + " bytes" : "refused (nil)") << "\n";
            ::close(c);
        }
    }
    if (which == "reuse") {
        std::cout << "== EventLoop: a descriptor closed without removeFd:, and its number reused\n";
        EventLoop& loop = EventLoop::shared();
        int p[2]; pipe(p);
        loop.addFd(p[0], (uint32_t)IoInterest::Read, [](uint32_t) {}, false);
        int old = p[0]; ::close(p[0]);                                  // closed; never removed from the loop
        int q[2]; pipe(q);                                              // the kernel hands the number out again
        std::cout << "   old fd " << old << ", new fd " << q[0] << (q[0] == old ? " (the same number)" : "") << "; addFd: on the new one -> " << std::flush;
        try { loop.addFd(q[0], (uint32_t)IoInterest::Read, [](uint32_t) {}, false); std::cout << "registered\n"; }
        catch (std::exception& e) { std::cout << "THREW: " << e.what() << "\n"; }
    }
    if (which == "onclose") {
        std::cout << "== a socket whose onClose: handler throws\n";
        auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
        int c = raw_connect(port);
        auto s = listener->accept();
        long calls = 0;
        s->onReadable([](Yeet::Core::Bytes) {});
        s->onClose([&] { ++calls; throw Yeet::Core::Exception("handler bug"); });
        ::close(c);                                                     // the peer goes away
        int devnull = ::open("/dev/null", O_WRONLY); int saved = dup(2); dup2(devnull, 2);   // the runtime reports each uncaught throw
        auto t0 = Clock::now(); long passes = 0;
        while (Clock::now() - t0 < std::chrono::milliseconds(300)) { EventLoop::shared().runOnce(100); ++passes; }
        dup2(saved, 2);
        std::cout << "   in 300 ms: onClose: was called " << calls << " time(s) over " << passes << " loop passes (it should be once)\n";
        std::cout << std::flush; _exit(0);
    }
    return 0;
}
