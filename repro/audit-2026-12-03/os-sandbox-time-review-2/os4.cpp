// Second pass on Foundation.OS: move/copy edge cases, arguments, Unix sockets.
#include "yeet_foundation_os.h"
#include <cstdio>
#include <functional>
#include <thread>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/resource.h>
using namespace Yeet::Foundation::OS;
static void t(const char* what, std::function<std::string()> f) {
    try { std::string r = f(); printf("   ok        %-56s %s\n", what, r.c_str()); }
    catch (const Yeet::Core::Exception& e) { printf("   raises    %-56s : %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
    catch (const std::exception& e) { printf("   NATIVE    %-56s : %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
}
int main() {
    std::string dir = File::makeTempDir();
    printf("== move and copy\n");
    File::write_toFile("payload", dir + "/a");
    t("moveFile: to another filesystem (/dev/shm)", [&] { OS::moveFile(dir + "/a", "/dev/shm/yeet_os4_moved"); std::string r = File::readAll("/dev/shm/yeet_os4_moved"); ::unlink("/dev/shm/yeet_os4_moved"); return "(moved: " + r + ")"; });
    File::write_toFile("payload", dir + "/b");
    t("copyFile: a file onto itself", [&] { OS::copyFile(dir + "/b", dir + "/b"); return "(file now: \"" + File::readAll(dir + "/b") + "\")"; });
    OS::mkdir(dir + "/d"); File::write_toFile("x", dir + "/d/inner");
    t("copyFile: a directory", [&] { OS::copyFile(dir + "/d", dir + "/d2"); return std::string(File::exists(dir + "/d2/inner") ? "(copied with contents)" : File::exists(dir + "/d2") ? "(made an EMPTY directory d2)" : "(nothing)"); });
    printf("== arguments\n");
    auto show = [](std::vector<std::string> argv, const char* key) { Args a = Args::parse(argv); return "option=\"" + a.option(key) + "\" flag=" + (a.flag(key) ? "yes" : "no") + " positionals=" + std::to_string(a.get_count()); };
    t("--count 5", [&] { return show({"--count", "5"}, "--count"); });
    t("--count -5        (a negative number)", [&] { return show({"--count", "-5"}, "--count"); });
    t("--count=5         (the = form)", [&] { return show({"--count=5"}, "--count"); });
    t("intOption:\"--count\" or:10 given --count -5", [&] { Args a = Args::parse({"--count", "-5"}); return std::to_string(a.intOption("--count", 10)); });
    t("intOption:\"--count\" or:10 given --count=5", [&] { Args a = Args::parse({"--count=5"}); return std::to_string(a.intOption("--count", 10)); });
    printf("== unix sockets\n");
    File::write_toFile("important", dir + "/important.txt");
    t("listenOnPath: a path where a regular file is", [&] { auto l = UnixSocket::listenOnPath(dir + "/important.txt"); return std::string("(listening; the file that was there is gone)"); });
    { int sp[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sp); auto s = std::make_shared<UnixSocket>(); s->_fd = sp[0]; s->_connected = true;
      (void)!write(sp[1], "abc", 3); ::close(sp[1]);
      struct rlimit rl = {1ull << 31, 1ull << 31}; setrlimit(RLIMIT_AS, &rl);
      t("readBytes: 16 GiB when the peer sent 3 bytes and closed", [&] { auto b = s->readBytes(16LL << 30); return std::to_string(b._buf.size()); }); }
    { int sp[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sp); auto s = std::make_shared<UnixSocket>(); s->_fd = sp[0]; s->_connected = true;
      std::thread feeder([&] { std::string chunk(1 << 16, 'x'); for (int i = 0; i < 64; ++i) if (send(sp[1], chunk.data(), chunk.size(), MSG_NOSIGNAL) < 0) break; ::close(sp[1]); });
      t("readLine: 4 MiB with no newline, then close", [&] { std::string l = s->readLine(); return "returned a \"line\" of " + std::to_string(l.size()) + " bytes"; });
      s->close();          // so the feeder's next send fails instead of waiting for a reader
      feeder.join(); }
}
