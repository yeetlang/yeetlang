// The DBus client against a scripted peer: what it does with messages that are split,
// big-endian, malformed or enormous.
#include "yeet_system_dbus.h"
#include "fakebus.h"
#include <cstdio>
#include <chrono>
#include <fstream>
#include <sys/wait.h>
#include <sys/resource.h>
using namespace Yeet::System::DBus;
static long rss_mb() { std::ifstream f("/proc/self/statm"); long a, b; f >> a >> b; return b * 4 / 1024; }
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(8); struct rlimit rl = {4LL << 30, 4LL << 30}; setrlimit(RLIMIT_AS, &rl); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::bad_alloc&) { r = "OUT OF MEMORY (std::bad_alloc under a 4 GiB limit)"; }
        printf("   %-58s -> %s\n", what, r.substr(0, 150).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-58s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe after 8 s)" : "PROCESS KILLED");
}
static std::string describe(DBusSignalPtr s) { return s ? "signal " + s->get_member() + "(\"" + s->stringAt(0) + "\")" : std::string("nothing"); }
int main() {
    printf("== a message that arrives in two pieces, either side of a timeout\n");
    child("waitSignal:100, then waitSignal:2000 twice", [] {
        fake::Bus bus([](int fd) { auto a = fake::build(fake::signal("First", "one")), b = fake::build(fake::signal("Second", "two"));
            fake::send_all(fd, a, 0, 9); usleep(400000); fake::send_all(fd, a, 9); fake::send_all(fd, b); usleep(1500000); });
        auto c = DBusConnection::connectAddress(bus.address);
        std::string r = describe(c->waitSignal(100)); r += "; " + describe(c->waitSignal(2000)); r += "; " + describe(c->waitSignal(2000)); return r; });
    printf("== a big-endian message (the format allows either byte order), then a little-endian one\n");
    child("waitSignal:2000 twice", [] {
        fake::Bus bus([](int fd) { fake::send_all(fd, fake::build(fake::signal("Big", "endian", true))); fake::send_all(fd, fake::build(fake::signal("Little", "endian"))); usleep(1500000); });
        auto c = DBusConnection::connectAddress(bus.address);
        std::string r = describe(c->waitSignal(2000)); r += "; " + describe(c->waitSignal(2000)); return r; });
    printf("== hostile bodies\n");
    child("an array of empty structs, signature a(), 8 bytes", [] {
        fake::Bus bus([](int fd) { fake::Msg m; m.bodySig = "a()"; fake::Out o; o.u32(8); o.align(8); for (int i = 0; i < 8; ++i) o.u8(0); m.body = o.b; fake::send_all(fd, fake::build(m)); usleep(6000000); });
        auto c = DBusConnection::connectAddress(bus.address); auto s = c->waitSignal(3000); return std::string(s ? "delivered, " + std::to_string(s->count()) + " argument(s)" : "not delivered"); });
    child("an array of 32 MiB of bytes, signature ay", [] {
        fake::Bus bus([](int fd) { fake::Msg m; m.bodySig = "ay"; fake::Out o; o.u32(32u << 20); o.b.resize(o.b.size() + (32u << 20), 'x'); m.body = o.b; fake::send_all(fd, fake::build(m)); usleep(6000000); });
        auto c = DBusConnection::connectAddress(bus.address); long before = rss_mb(); auto s = c->waitSignal(6000);
        return std::string(s ? "delivered" : "not delivered") + "; memory grew by " + std::to_string(rss_mb() - before) + " MiB for a 32 MiB message"; });
    child("signature ss, but the body holds one string", [] {
        fake::Bus bus([](int fd) { fake::Msg m = fake::signal("Short", "only"); m.bodySig = "ss"; fake::send_all(fd, fake::build(m)); usleep(1500000); });
        auto c = DBusConnection::connectAddress(bus.address); auto s = c->waitSignal(2000);
        return std::string(s ? "delivered with " + std::to_string(s->count()) + " argument(s): \"" + s->stringAt(0) + "\", \"" + s->stringAt(1) + "\"" : "not delivered"); });
    child("a header that is not a D-Bus message at all", [] {
        fake::Bus bus([](int fd) { std::vector<uint8_t> junk(64, 0x41); fake::send_all(fd, junk); fake::send_all(fd, fake::build(fake::signal("After", "junk"))); usleep(1500000); });
        auto c = DBusConnection::connectAddress(bus.address); std::string r = describe(c->waitSignal(1000)); r += std::string("; isConnected=") + (c->get_isConnected() ? "true" : "false"); return r; });
    printf("== timeouts\n");
    child("waitSignal:0 on a quiet connection", [] {
        fake::Bus bus([](int fd) { usleep(6000000); });
        auto c = DBusConnection::connectAddress(bus.address); auto t0 = std::chrono::steady_clock::now(); auto s = c->waitSignal(0);
        return describe(s) + " after " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) + " ms"; });
    child("waitSignal:300 while replies to nobody keep arriving", [] {
        fake::Bus bus([](int fd) { for (int i = 0; i < 30; ++i) { fake::Msg m; m.type = 2; m.replySerial = 4242; fake::send_all(fd, fake::build(m)); usleep(100000); } });
        auto c = DBusConnection::connectAddress(bus.address); auto t0 = std::chrono::steady_clock::now(); auto s = c->waitSignal(300);
        return describe(s) + " after " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) + " ms"; });
    child("connecting to a socket that accepts and says nothing", [] {
        char t[] = "/tmp/mute.XXXXXX"; std::string p = std::string(mkdtemp(t)) + "/s"; int l = socket(AF_UNIX, SOCK_STREAM, 0); sockaddr_un a{}; a.sun_family = AF_UNIX; strcpy(a.sun_path, p.c_str()); bind(l, (sockaddr*)&a, sizeof a); listen(l, 1);
        auto t0 = std::chrono::steady_clock::now(); try { DBusConnection::connectAddress("unix:path=" + p); } catch (const Yeet::Core::Exception& e) { return std::string("raises after ") + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) + " ms"; }
        return std::string("connected?"); });
    printf("== the peer goes away\n");
    child("emitSignal … send after the bus has closed the connection", [] {
        fake::Bus bus([](int fd) {}); auto c = DBusConnection::connectAddress(bus.address); usleep(200000);
        auto e = c->emitSignal("/p", "org.example.I", "Gone"); e->addString("x"); e->send(); e = c->emitSignal("/p", "org.example.I", "Gone"); e->send();
        return std::string("returned normally; isConnected=") + (c->get_isConnected() ? "true" : "false"); });
}
