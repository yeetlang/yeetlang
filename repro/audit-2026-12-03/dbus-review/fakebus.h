// A scripted stand-in for a bus (or a hostile peer) on a Unix socket: it does the SASL
// exchange and answers Hello, then runs the script it was given on the connection.
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstdlib>
namespace fake {
struct Out {                                   // a marshalling buffer, either byte order
    std::vector<uint8_t> b; bool be;
    explicit Out(bool bigEndian = false) : be(bigEndian) {}
    void align(size_t a) { while (b.size() % a) b.push_back(0); }
    void u8(uint8_t v) { b.push_back(v); }
    void u32(uint32_t v) { align(4); for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (be ? 24 - 8 * i : 8 * i))); }
    void str(const std::string& s) { u32((uint32_t)s.size()); b.insert(b.end(), s.begin(), s.end()); b.push_back(0); }
    void sig(const std::string& s) { u8((uint8_t)s.size()); b.insert(b.end(), s.begin(), s.end()); b.push_back(0); }
};
struct Msg { uint8_t type = 4; uint32_t serial = 7, replySerial = 0; std::string path = "/p", iface = "org.example.I", member = "M", sender = ":1.5", bodySig; std::vector<uint8_t> body; bool be = false; };
inline std::vector<uint8_t> build(const Msg& m) {
    Out w(m.be);
    w.u8(m.be ? 'B' : 'l'); w.u8(m.type); w.u8(0); w.u8(1); w.u32((uint32_t)m.body.size()); w.u32(m.serial);
    size_t lenPos = w.b.size(); w.u32(0); w.align(8); size_t start = w.b.size();
    auto fs = [&](uint8_t code, char t, const std::string& s) { w.align(8); w.u8(code); w.sig(std::string(1, t)); if (t == 'g') w.sig(s); else w.str(s); };
    if (m.type == 4 || m.type == 1) { fs(1, 'o', m.path); fs(2, 's', m.iface); fs(3, 's', m.member); }
    if (m.replySerial) { w.align(8); w.u8(5); w.sig("u"); w.u32(m.replySerial); }
    fs(7, 's', m.sender);
    if (!m.bodySig.empty()) fs(8, 'g', m.bodySig);
    uint32_t len = (uint32_t)(w.b.size() - start);
    for (int i = 0; i < 4; ++i) w.b[lenPos + i] = (uint8_t)(len >> (m.be ? 24 - 8 * i : 8 * i));
    w.align(8); w.b.insert(w.b.end(), m.body.begin(), m.body.end());
    return w.b;
}
inline Msg signal(const std::string& member, const std::string& text, bool be = false) { Msg m; m.member = member; m.be = be; m.bodySig = "s"; Out o(be); o.str(text); m.body = o.b; return m; }
inline bool read_n(int fd, uint8_t* p, size_t n) { size_t off = 0; while (off < n) { ssize_t r = ::read(fd, p + off, n - off); if (r <= 0) return false; off += (size_t)r; } return true; }
inline bool read_msg(int fd, std::vector<uint8_t>& m) {          // little-endian only: what the client sends
    uint8_t h[16]; if (!read_n(fd, h, 16)) return false;
    uint32_t body, fl; memcpy(&body, h + 4, 4); memcpy(&fl, h + 12, 4);
    size_t total = 16 + fl; total += (8 - total % 8) % 8; total += body;
    m.assign(h, h + 16); m.resize(total); return total == 16 || read_n(fd, m.data() + 16, total - 16);
}
inline void send_all(int fd, const std::vector<uint8_t>& b, size_t from = 0, size_t to = (size_t)-1) { if (to > b.size()) to = b.size(); size_t off = from; while (off < to) { ssize_t w = ::send(fd, b.data() + off, to - off, MSG_NOSIGNAL); if (w <= 0) return; off += (size_t)w; } }
struct Bus {
    std::string path, address; int lfd = -1; std::thread th;
    explicit Bus(std::function<void(int)> script) {
        char t[] = "/tmp/fakebus.XXXXXX"; std::string dir = mkdtemp(t); path = dir + "/bus"; address = "unix:path=" + path;
        lfd = ::socket(AF_UNIX, SOCK_STREAM, 0); sockaddr_un a{}; a.sun_family = AF_UNIX; strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
        ::bind(lfd, (sockaddr*)&a, sizeof a); ::listen(lfd, 1);
        th = std::thread([this, script] {
            int fd = ::accept(lfd, nullptr, nullptr); if (fd < 0) return;
            char c; std::string line; ::read(fd, &c, 1);                                 // the leading NUL
            while (::read(fd, &c, 1) == 1 && c != '\n') line.push_back(c);               // AUTH EXTERNAL …
            const char ok[] = "OK 0123456789abcdef0123456789abcdef\r\n"; ::send(fd, ok, sizeof ok - 1, MSG_NOSIGNAL);
            line.clear(); while (::read(fd, &c, 1) == 1 && c != '\n') line.push_back(c); // BEGIN
            std::vector<uint8_t> hello; if (!read_msg(fd, hello)) { ::close(fd); return; }
            uint32_t serial; memcpy(&serial, hello.data() + 8, 4);
            Msg r; r.type = 2; r.replySerial = serial; r.sender = "org.freedesktop.DBus"; r.bodySig = "s"; Out o; o.str(":1.99"); r.body = o.b;
            send_all(fd, build(r));
            script(fd);
            ::shutdown(fd, SHUT_RDWR); ::close(fd);
        });
    }
    ~Bus() { if (lfd >= 0) { ::shutdown(lfd, SHUT_RDWR); ::close(lfd); } if (th.joinable()) th.join(); ::unlink(path.c_str()); ::rmdir(path.substr(0, path.rfind('/')).c_str()); }
};
}  // namespace fake
