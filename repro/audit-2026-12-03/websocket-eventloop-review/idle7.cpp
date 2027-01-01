// A wss:// connection that is simply quiet for a while.
#include "yeet_net_websocket.h"
#include "yeet_net_sockets.h"
#include "yeet_foundation_crypto.h"
#include <iostream>
#include <thread>
#include <chrono>
using namespace Yeet::Net::WebSocket; using namespace Yeet::Net::Sockets; using namespace Yeet::Foundation::Crypto;
using Clock = std::chrono::steady_clock;
int main() {
    auto key = KeyPair::generateEC("P-256");
    auto ctx = TLSContext::serverWithCertificate(Certificate::selfSignedWith(key, "localhost", 1), key);
    auto listener = Socket::listenOnPort(0); int port = (int)listener->localPort();
    std::thread srv([&]{ try { auto c = WebSocket::acceptSecure(TLSSocket::acceptOn(listener.shared(), ctx.shared()).shared());
                               std::this_thread::sleep_for(std::chrono::seconds(34)); c->sendText("still here"); std::this_thread::sleep_for(std::chrono::seconds(1)); } catch (...) {} });
    auto c = WebSocket::connectVerify("wss://localhost:" + std::to_string(port) + "/", false);
    auto t0 = Clock::now();
    auto m = c->receive();
    double s = std::chrono::duration<double>(Clock::now() - t0).count();
    std::cout << "== wss://, the server sends its first message after 34 s of silence\n";
    std::cout << "   receive returned after " << s << " s: " << (m ? "the message \"" + m->text() + "\"" : std::string("nil — the connection is reported CLOSED (isOpen ") + (c->get_isOpen() ? "true" : "false") + "), though the peer never closed it") << "\n";
    srv.join();
    return 0;
}
