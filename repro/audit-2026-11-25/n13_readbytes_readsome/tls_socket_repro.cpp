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
    int fails=0;
    const char* CERT="/tmp/t13/cert.pem"; const char* KEY="/tmp/t13/key.pem";
    auto ctx = TLSContext::serverWithCertFile(CERT, KEY);
    auto lis = Socket::listenOnHost("127.0.0.1", 0);
    int64_t port = lis->localPort();

    // Test A: TLS readSome up-to-n short message both directions
    {
        std::string got;
        std::thread srv([&]{
            try{
                auto s = TLSSocket::acceptOn(lis.shared(), ctx);
                Bytes b = s->readSome(64);
                got = txt(b);
                s->writeString("hi-" + got);
                s->close();
            }catch(const std::exception&e){ printf("srvA exc: %s\n", e.what()); }
        });
        auto c = TLSSocket::connectVerify("127.0.0.1", port, false);
        c->writeString("world");
        Bytes resp = c->readSome(128);
        srv.join(); c->close();
        if(got!="world"){printf("A FAIL server got '%s'\n",got.c_str());fails++;} else printf("A ok server readSome '%s'\n",got.c_str());
        if(txt(resp)!="hi-world"){printf("A FAIL client got '%s'\n",txt(resp).c_str());fails++;} else printf("A ok client readSome '%s'\n",txt(resp).c_str());
    }

    // Test B: TLS readBytes exactly-n throws on short+EOF
    {
        std::thread srv([&]{
            try{ auto s = TLSSocket::acceptOn(lis.shared(), ctx); s->writeString("abc"); s->close(); }
            catch(const std::exception&e){ printf("srvB exc: %s\n", e.what()); }
        });
        auto c = TLSSocket::connectVerify("127.0.0.1", port, false);
        bool threw=false; std::string msg;
        try{ Bytes b=c->readBytes(5); (void)b; }catch(const SocketException&e){ threw=true; msg=e.what(); }
        srv.join(); c->close();
        if(!threw){printf("B FAIL: TLS readBytes(5) did not throw\n");fails++;} else printf("B ok TLS readBytes threw: %s\n",msg.c_str());
    }

    // Test C: TLS readSome empty on clean close_notify
    {
        std::thread srv([&]{
            try{ auto s = TLSSocket::acceptOn(lis.shared(), ctx); s->close(); } // sends close_notify
            catch(const std::exception&e){ printf("srvC exc: %s\n", e.what()); }
        });
        auto c = TLSSocket::connectVerify("127.0.0.1", port, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        bool threw=false, empty=false;
        try{ Bytes b=c->readSome(16); empty=b._buf.empty(); }catch(const SocketException&e){ threw=true; printf("C note threw %s\n",e.what()); }
        srv.join(); c->close();
        if(threw||!empty){printf("C FAIL TLS readSome EOF empty=%d threw=%d\n",empty,threw);fails++;} else printf("C ok TLS readSome empty on clean close\n");
    }

    lis->close();
    printf(fails?"\nRESULT: %d FAIL\n":"\nRESULT: all passed\n", fails);
    return fails?1:0;
}
