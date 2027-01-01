// Run against the sources as delivered in (before the third-review fixes).
#include "yeet_net_http.h"
#include "yeet_foundation_crypto.h"
#include <iostream>
using namespace Yeet::Net::HTTP; using namespace Yeet::Foundation::Crypto;
struct Sink : StreamSink { size_t n = 0; void onStatus(int64_t) override {} void onHeader(const std::string&) override {} void onChunk(const std::string& c) override { n += c.size(); } void onDone() override {} };
struct H : StreamHandler { void onChunk(const std::string&) override {} void onDone() override {} };
static std::string b64url(const std::string& raw) { std::string s = Base64Impl::encode(raw); for (char& c : s) { if (c=='+') c='-'; else if (c=='/') c='_'; } while (!s.empty() && s.back()=='=') s.pop_back(); return s; }
static std::string unhex(const std::string& h) { std::string o; for (size_t i = 0; i + 1 < h.size(); i += 2) o += (char)std::stoi(h.substr(i, 2), nullptr, 16); return o; }
int main(int, char** argv) {
    std::string P = argv[1], A = "http://127.0.0.1:" + P;
    std::cout << "== stream with maxResponseBytes 1024, redirect carrying a 2 MiB body\n";
    auto o = HTTPOptions::create(); o->setMaxResponseBytes(1024); o->setTimeoutMs(8000);
    auto s = std::make_shared<Sink>();
    try { HTTPStream::streamRequest("GET", A + "/bigredirect", "", {}, o, s); std::cout << "   followed; the 2 MiB was read and dropped, no error\n"; }
    catch (std::exception& e) { std::cout << "   threw: " << e.what() << "\n"; }
    std::cout << "== HTTPStream.stream to a closed port\n";
    try { HTTPStream::stream("http://127.0.0.1:1/", "{}", {}, std::make_shared<H>()); }
    catch (ConnectionException&) { std::cout << "   ConnectionException\n"; }
    catch (NetworkException&) { std::cout << "   plain NetworkException (not a ConnectionException)\n"; }
    std::cout << "== header {\"x\":{\"alg\":\"HS256\"},\"alg\":\"none\"}, correctly signed\n";
    std::string in = b64url("{\"x\":{\"alg\":\"HS256\"},\"alg\":\"none\"}") + "." + b64url("{\"sub\":\"a\"}");
    std::cout << "   verifyHS256 -> " << JWT::verifyHS256(in + "." + b64url(unhex(Hash::hmacSha256(in, "k"))), "k") << "\n";
    return 0;
}
