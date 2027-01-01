#include "yeet_net_sockets.h"
#include <cstdio>
#include <thread>
#include <chrono>
#include <string>
namespace Yeet { namespace Core { void _console_flush_out(){} void _yeet_restore_terminal() noexcept {} } }
using namespace Yeet::Net::Sockets;
using Yeet::Core::Bytes;
static std::string txt(const Bytes& b){ return std::string(reinterpret_cast<const char*>(b._buf.data()), b._buf.size()); }

int main(){
    int fails = 0;
    // Server listens; client connects.
    auto lis = Socket::listenOnHost("127.0.0.1", 0);
    int64_t port = lis->localPort();

    // --- Test A: readSome returns up-to-n (short message) ---
    {
        std::string got;
        std::thread srv([&]{
            auto c = lis->accept();
            Bytes b = c.shared()->readSome(64);   // should return the 5 bytes "world"
            got = txt(b);
            c.shared()->writeString("hello-" + got); // reply short then close
            c.shared()->close();
        });
        auto c = Socket::connect("127.0.0.1", port);
        c->writeString("world");
        Bytes resp = c->readSome(128);            // up to 128, gets "hello-world"
        srv.join();
        c->close();
        if (got != "world"){ printf("A FAIL: server readSome got '%s'\n", got.c_str()); fails++; }
        else printf("A ok: readSome up-to-n returned '%s'\n", got.c_str());
        if (txt(resp) != "hello-world"){ printf("A FAIL: client readSome got '%s'\n", txt(resp).c_str()); fails++; }
        else printf("A ok: client readSome got '%s'\n", txt(resp).c_str());
    }

    // --- Test B: readBytes exactly-n throws if peer closes before n ---
    {
        std::thread srv([&]{
            auto c = lis->accept();
            c.shared()->writeString("abc");  // 3 bytes then close
            c.shared()->close();
        });
        auto c = Socket::connect("127.0.0.1", port);
        bool threw = false; std::string msg;
        try { Bytes b = c->readBytes(5); (void)b; }
        catch (const SocketException& e){ threw = true; msg = e.what(); }
        srv.join();
        c->close();
        if (!threw){ printf("B FAIL: readBytes(5) did not throw on short+EOF\n"); fails++; }
        else printf("B ok: readBytes exactly-n threw: %s\n", msg.c_str());
    }

    // --- Test C: readSome empty on clean EOF ---
    {
        std::thread srv([&]{
            auto c = lis->accept();
            c.shared()->close();   // immediate clean close
        });
        auto c = Socket::connect("127.0.0.1", port);
        // give the server a moment to close
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        bool threw=false; bool empty=false;
        try { Bytes b = c->readSome(16); empty = b._buf.empty(); }
        catch(const SocketException& e){ threw=true; printf("C note: threw %s\n", e.what()); }
        srv.join(); c->close();
        if (threw || !empty){ printf("C FAIL: readSome on clean EOF (empty=%d threw=%d)\n", empty, threw); fails++; }
        else printf("C ok: readSome returned empty on clean EOF\n");
    }

    lis->close();
    printf(fails? "\nRESULT: %d FAIL\n" : "\nRESULT: all passed\n", fails);
    return fails?1:0;
}
