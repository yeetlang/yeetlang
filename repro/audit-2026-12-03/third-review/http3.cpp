// Third adversarial pass — Yeet.Net.HTTP after the second-review fixes.
#include "yeet_net_http.h"
#include <iostream>
#include <sys/stat.h>
#include <fstream>
#include <curl/curl.h>
using namespace Yeet::Net::HTTP;
static std::string enc(const std::string& s) { return URL::encode(s); }
int main(int, char** argv) {
    std::string P = argv[1], which = argv[2];
    std::string A = "http://127.0.0.1:" + P;
    auto last = [&]{ return HTTP::get(A + "/last").body; };
    auto has = [&](const std::string& l, const char* h){ return l.find(std::string("\"") + h + "\"") != std::string::npos; };
    if (which == "userinfo") {
        std::cout << "== credentials in the URL, redirect to another host (no caller headers)\n";
        for (std::string loc : {"http://localhost:" + P + "/landing", "//localhost:" + P + "/landing"}) {
            try { HTTP::get("http://alice:s3cret@127.0.0.1:" + P + "/r?to=" + enc(loc)); } catch (std::exception& e) { std::cout << "   threw: " << e.what() << "\n"; }
            std::string l = last();
            std::cout << "   Location: " << loc << "\n     landed on " << (l.find("/landing") != std::string::npos ? "landing" : "?")
                      << "; Authorization " << (has(l, "authorization") ? "SENT to the new host: " + l.substr(l.find("authorization"), 50) : "not sent") << "\n";
        }
    }
    if (which == "location") {
        std::cout << "== Location values a real server sends\n";
        for (std::string loc : {std::string("/landing page"), std::string("/caf\xc3\xa9"), std::string("/a?q=x y"), std::string("/ok#frag")}) {
            try { auto r = HTTP::get(A + "/r?to=" + enc(loc)); std::cout << "   Location: " << loc << " -> status " << r.status << ", server saw " << last().substr(0, 40) << "\n"; }
            catch (std::exception& e) { std::cout << "   Location: " << loc << " -> THREW: " << std::string(e.what()).substr(0, 90) << "\n"; }
            CURL* c = curl_easy_init(); long code = 0;
            curl_easy_setopt(c, CURLOPT_URL, (A + "/r?to=" + enc(loc)).c_str()); curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, +[](char*, size_t s, size_t n, void*) { return s * n; });
            CURLcode rc = curl_easy_perform(c); curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code); curl_easy_cleanup(c);
            std::cout << "       (libcurl following by itself: " << (rc == CURLE_OK ? "status " + std::to_string(code) : std::string(curl_easy_strerror(rc))) << ")\n";
        }
    }
    if (which == "redact") {
        std::cout << "== what an exception message shows of the URL\n";
        for (const char* u : {"http://alice:pa?ss@127.0.0.1:1/x", "http://alice:pa#ss@127.0.0.1:1/x", "http://alice:pa/ss@127.0.0.1:1/x",
                              "http://alice:hunter2@127.0.0.1:1/x?k=v", "http://127.0.0.1:1/x;jsessionid=SECRET", "http://127.0.0.1:1/reset/TOKEN123"}) {
            try { HTTP::get(u); std::cout << "   " << u << " -> no error\n"; }
            catch (std::exception& e) { std::cout << "   " << u << "\n     -> " << e.what() << "\n"; }
        }
    }
    if (which == "mode") {
        std::cout << "== downloadToFile over an existing file: is its mode kept?\n";
        for (mode_t um : {(mode_t)022, (mode_t)077}) {
            ::umask(um);
            std::string f = "/tmp/yeet_r3_mode.bin"; ::unlink(f.c_str());
            { std::ofstream o(f); o << "old"; } ::chmod(f.c_str(), 0664);
            HTTPStream::downloadToFile(A + "/file", f, nullptr);
            struct stat st; ::stat(f.c_str(), &st);
            printf("   umask %03o: was 0664, now %04o\n", (unsigned)um, (unsigned)(st.st_mode & 07777));
            ::unlink(f.c_str());
        }
    }
    if (which == "chain") {
        std::cout << "== sibling reached through the parent: api.example.localhost -> example.localhost -> cdn.example.localhost\n";
        std::string hop2 = "http://cdn.example.localhost:" + P + "/landing";
        std::string hop1 = "http://example.localhost:" + P + "/r?to=" + enc(hop2);
        try { HTTP::get("http://api.example.localhost:" + P + "/r?to=" + enc(hop1), {"X-API-Key: SECRET"});
              std::string l = last(); std::cout << "   landed host " << l.substr(l.find("\"host\""), 45) << "; X-API-Key " << (has(l, "x-api-key") ? "SENT" : "not sent") << "\n"; }
        catch (std::exception& e) { std::cout << "   threw: " << e.what() << "\n"; }
    }
    return 0;
}
