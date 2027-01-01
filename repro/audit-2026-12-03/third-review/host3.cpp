#include "yeet_net_http.h"
#include <iostream>
using namespace Yeet::Net::HTTP;
int main(int, char** argv) {
    std::string P = argv[1];
    std::string to = "http://api.example.localhost:" + P + "/landing";
    HTTP::get("http://example.localhost:" + P + "/r?to=" + URL::encode(to), {"Host: example.localhost:" + P, "X-API-Key: K"});
    std::string l = HTTP::get("http://127.0.0.1:" + P + "/last").body;
    std::cout << "== a caller-supplied Host header, redirect example.localhost -> api.example.localhost (same site)\n";
    std::cout << "   connected to api.example.localhost; the request there carried " << l.substr(l.find("\"host\""), 40) << "\n";
    return 0;
}
