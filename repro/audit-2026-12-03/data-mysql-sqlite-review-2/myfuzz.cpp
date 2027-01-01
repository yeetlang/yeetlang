// ASan/UBSan fuzz of the MySQL client against a scripted peer: mutated handshakes,
// text result sets and prepared (binary) result sets. The peer's bytes are written in
// advance and its write side shut, so the client sees EOF instead of waiting.
#include "yeet_database_mysql.h"
#include <sys/socket.h>
#include <unistd.h>
#include <random>
#include <map>
#include <chrono>
#include <cstdio>
using namespace Yeet::Database::MySQL;
using Pkt = std::vector<uint8_t>;
static std::mt19937_64 rng(777);
static void frame(Pkt& out, const Pkt& p, uint8_t seq) { out.push_back(p.size()); out.push_back(p.size() >> 8); out.push_back(p.size() >> 16); out.push_back(seq); out.insert(out.end(), p.begin(), p.end()); }
static Pkt lenstr(const std::string& s) { Pkt p; p.push_back((uint8_t)s.size()); p.insert(p.end(), s.begin(), s.end()); return p; }
static Pkt colDef(const std::string& name, uint8_t type) { Pkt p; for (const char* f : {"def","db","t","t"}) { auto x = lenstr(f); p.insert(p.end(), x.begin(), x.end()); } auto n = lenstr(name); p.insert(p.end(), n.begin(), n.end()); p.insert(p.end(), n.begin(), n.end()); Pkt fx = {0x0C,45,0,0xFF,0,0,0,type,0,0,0,0,0}; p.insert(p.end(), fx.begin(), fx.end()); return p; }
static Pkt eofp() { return {0xFE,0,0,2,0}; }
static Pkt handshake(const char* plugin) {
    Pkt p = {10}; for (char c : std::string("8.0.36")) p.push_back(c); p.push_back(0);
    Pkt rest = {1,0,0,0, 'a','b','c','d','e','f','g','h', 0, 0xFF,0xF7, 45, 2,0, 0xFF,0x81, 21, 0,0,0,0,0,0,0,0,0,0, 'i','j','k','l','m','n','o','p','q','r','s','t',0};
    p.insert(p.end(), rest.begin(), rest.end()); for (const char* c = plugin; *c; ++c) p.push_back(*c); p.push_back(0); return p;
}
static void mutate(Pkt& s) {
    int n = 1 + rng() % 4;
    for (int k = 0; k < n; ++k) {
        size_t pos = s.empty() ? 0 : rng() % s.size();
        switch (rng() % 7) {
            case 0: if (!s.empty()) s[pos] ^= (uint8_t)(1u << (rng() % 8)); break;
            case 1: if (!s.empty()) s[pos] = (uint8_t)rng(); break;
            case 2: s.insert(s.begin() + pos, (uint8_t)rng()); break;
            case 3: if (!s.empty()) s.erase(s.begin() + pos); break;
            case 4: if (!s.empty()) s.resize(pos); break;
            case 5: if (!s.empty()) { static const uint8_t v[] = {0,1,0xFB,0xFC,0xFD,0xFE,0xFF,0x7F,0x80}; s[pos] = v[rng() % 9]; } break;
            case 6: if (s.size() > 8) { size_t a = rng() % (s.size() - 4); s.insert(s.begin() + pos, s.begin() + a, s.begin() + a + 4); } break;
        }
    }
}
int main(int argc, char** argv) {
    double seconds = argc > 1 ? atof(argv[1]) : 20;
    // three seed streams
    std::vector<std::pair<const char*, Pkt>> seeds;
    { Pkt s; frame(s, handshake("mysql_native_password"), 0); frame(s, Pkt{0,0,0,2,0,0,0}, 2); seeds.push_back({"handshake-native", s}); }
    { Pkt s; frame(s, handshake("caching_sha2_password"), 0); frame(s, Pkt{1,3}, 2); frame(s, Pkt{0,0,0,2,0,0,0}, 3); seeds.push_back({"handshake-sha2-fast", s}); }
    { Pkt s; frame(s, handshake("caching_sha2_password"), 0); Pkt sw = {0xFE}; for (char c : std::string("mysql_native_password")) sw.push_back(c); sw.push_back(0); for (int i = 0; i < 20; ++i) sw.push_back('x'); sw.push_back(0); frame(s, sw, 2); frame(s, Pkt{0,0,0,2,0,0,0}, 4); seeds.push_back({"handshake-switch", s}); }
    { Pkt s; frame(s, handshake("caching_sha2_password"), 0); frame(s, Pkt{1,4}, 2); Pkt key = {1}; for (char c : std::string("-----BEGIN PUBLIC KEY-----\nMFwwDQYJKoZIhvcNAQEBBQADSwAwSAJBAK\n-----END PUBLIC KEY-----\n")) key.push_back(c); frame(s, key, 4); frame(s, Pkt{0,0,0,2,0,0,0}, 6); seeds.push_back({"handshake-sha2-full", s}); }
    { Pkt s; frame(s, Pkt{3}, 1); frame(s, colDef("a", 0xFD), 2); frame(s, colDef("b", 3), 3); frame(s, colDef("c", 12), 4); frame(s, eofp(), 5);
      Pkt r; auto x = lenstr("hello"); r.insert(r.end(), x.begin(), x.end()); x = lenstr("42"); r.insert(r.end(), x.begin(), x.end()); r.push_back(0xFB); frame(s, r, 6); frame(s, eofp(), 7); seeds.push_back({"text-result", s}); }
    { Pkt s; frame(s, Pkt{0, 5,0,0,0, 4,0, 1,0, 0, 0,0}, 1); frame(s, colDef("?", 0xFD), 2); frame(s, eofp(), 3);
      uint8_t types[] = {0xFD, 3, 12, 11}; for (int i = 0; i < 4; ++i) frame(s, colDef(std::string(1, 'a' + i), types[i]), 4 + i); frame(s, eofp(), 8);
      frame(s, Pkt{4}, 1); for (int i = 0; i < 4; ++i) frame(s, colDef(std::string(1, 'a' + i), types[i]), 2 + i); frame(s, eofp(), 6);
      Pkt r = {0, 0, 2,'h','i', 7,0,0,0, 7, 0xE8,7,12,5,10,20,30, 8, 0, 1,0,0,0, 2,3,4}; frame(s, r, 7); frame(s, eofp(), 8); seeds.push_back({"binary-result", s}); }
    for (auto& [name, seed] : seeds) {
        long runs = 0, okRuns = 0; auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < seconds) {
            Pkt in = seed; if (runs) mutate(in);
            int sp[2]; if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp)) return 2;
            ssize_t w = ::send(sp[1], in.data(), in.size(), MSG_NOSIGNAL); (void)w; shutdown(sp[1], SHUT_WR);
            auto db = std::make_shared<MySQLDB>(); db->_fd = sp[0]; MySQLDB::_set_io_timeout(sp[0], 200);
            try {
                std::string n = name;
                if (n.rfind("handshake", 0) == 0) db->_authenticate("h", "db", "user", "secret", "DISABLED");
                else if (n == "text-result") { auto rows = db->query("SELECT 1"); for (auto& r : rows) for (auto& c : r->columnNames()) { (void)r->text(c); (void)r->get_int(c); (void)r->get_float(c); (void)r->get_bool(c); } }
                else { auto rows = db->query_params("SELECT ?", {"x"}); for (auto& r : rows) for (auto& c : r->columnNames()) (void)r->text(c); }
                ++okRuns;
            } catch (const Yeet::Core::Exception&) {} catch (const std::exception& e) { static std::map<std::string,int> seen; if (!seen[e.what()]++) { printf("      NON-YEET EXCEPTION: %s\n      input:", e.what()); for (size_t q = 0; q < in.size() && q < 90; ++q) printf(" %02x", in[q]); printf("\n"); } }
            if (db->_fd >= 0) { ::close(db->_fd); db->_fd = -1; }
            ::close(sp[1]); ++runs;
        }
        printf("   %-22s %8ld inputs, %7ld completed without an exception\n", name, runs, okRuns); fflush(stdout);
    }
}
