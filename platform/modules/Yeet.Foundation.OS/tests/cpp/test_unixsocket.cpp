// test_unixsocket.cpp — NET-3: AF_UNIX stream sockets + SCM_RIGHTS fd passing (OS module).
// Client/server and fd passing need separate fd tables, so these fork().

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <vector>
#include <unistd.h>
#include <fcntl.h>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

TEST_CASE("UnixSocket stream: connect/listen/accept + data", "[net][unix]") {
    const char* path = "/tmp/yeet_uds_stream.sock";
    ::unlink(path);
    auto server = UnixSocket::listenOnPath(path);
    REQUIRE(server != nullptr);

    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {                                   // child: client
        ::usleep(50 * 1000);
        auto c = UnixSocket::connectPath(path);
        if (c) { c->writeString("hello-uds\n"); c->close(); }
        _exit(c ? 0 : 1);
    }
    auto conn = server->acceptTimeoutMs(3000);
    REQUIRE(conn != nullptr);
    REQUIRE(conn->readLine() == "hello-uds");
    int status = 0; ::waitpid(pid, &status, 0);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);
    conn->close(); server->close();
    ::unlink(path);
}

TEST_CASE("UnixSocket abstract namespace", "[net][unix]") {
    std::string name = "yeet-uds-abstract-" + std::to_string(::getpid());
    auto server = UnixSocket::listenOnAbstract(name);
    REQUIRE(server != nullptr);

    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::usleep(50 * 1000);
        auto c = UnixSocket::connectAbstract(name);
        if (c) { c->writeString("abstract-ok\n"); c->close(); }
        _exit(c ? 0 : 1);
    }
    auto conn = server->acceptTimeoutMs(3000);
    REQUIRE(conn != nullptr);
    REQUIRE(conn->readLine() == "abstract-ok");
    int status = 0; ::waitpid(pid, &status, 0);
    REQUIRE(WEXITSTATUS(status) == 0);
    conn->close(); server->close();
}

TEST_CASE("UnixSocket SCM_RIGHTS: pass an open file descriptor", "[net][unix][fd]") {
    const char* path = "/tmp/yeet_uds_fd.sock";
    ::unlink(path);
    auto server = UnixSocket::listenOnPath(path);
    REQUIRE(server != nullptr);

    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {                                   // child opens a file and passes its fd
        ::usleep(50 * 1000);
        auto c = UnixSocket::connectPath(path);
        if (!c) _exit(1);
        char tmpl[] = "/tmp/yeet_uds_fileXXXXXX";
        int ffd = ::mkstemp(tmpl);
        if (ffd < 0) _exit(2);
        ::unlink(tmpl);                               // anonymous; the fd keeps it alive
        const char* payload = "PASSED-FD-OK";
        ::write(ffd, payload, ::strlen(payload));
        ::lseek(ffd, 0, SEEK_SET);                    // shared offset -> parent reads from 0
        c->sendFd(ffd);
        ::close(ffd); c->close();
        _exit(0);
    }
    auto conn = server->acceptTimeoutMs(3000);
    REQUIRE(conn != nullptr);
    int64_t rfd = conn->receiveFd();
    REQUIRE(rfd >= 0);
    // Reading from the received fd proves it refers to the child's file —
    // this process never opened it.
    char buf[64] = {0};
    ssize_t r = ::read((int)rfd, buf, sizeof(buf) - 1);
    REQUIRE(r == 12);
    REQUIRE(std::string(buf) == "PASSED-FD-OK");
    ::close((int)rfd);
    int status = 0; ::waitpid(pid, &status, 0);
    REQUIRE(WEXITSTATUS(status) == 0);
    conn->close(); server->close();
    ::unlink(path);
}

TEST_CASE("UnixSocket connect to a nonexistent path throws UnixSocketException with the path and reason", "[net][unix]") {
    // null-safety follow-up 5: connect*/listen*/accept are NonNull<UnixSocket> and throw on failure
    STATIC_REQUIRE(::std::is_same_v<decltype(UnixSocket::connectPath("")), ::Yeet::Core::NonNull<UnixSocket>>);
    STATIC_REQUIRE(::std::is_same_v<decltype(UnixSocket::listenOnPath("")), ::Yeet::Core::NonNull<UnixSocket>>);
    REQUIRE_THROWS_AS(UnixSocket::connectPath("/tmp/yeet-uds-does-not-exist-12345.sock"), UnixSocketException);
    REQUIRE_THROWS_WITH(UnixSocket::connectPath("/tmp/yeet-uds-does-not-exist-12345.sock"),
                        Catch::Matchers::ContainsSubstring("No such file or directory"));
}

// Review : acceptTimeoutMs: and FileWatcher nextTimeoutMs: waited with select,
// whose fd_set stops at descriptor 1023 — above it, FD_SET aborts the process.
TEST_CASE("UnixSocket acceptTimeoutMs: and FileWatcher nextTimeoutMs: work above descriptor 1023", "[net][unix][review]") {
    struct rlimit rl{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &rl) == 0);
    if (rl.rlim_cur < 2048) {
        rl.rlim_cur = (rl.rlim_max == RLIM_INFINITY || rl.rlim_max >= 2048) ? 2048 : rl.rlim_max;
        ::setrlimit(RLIMIT_NOFILE, &rl);
    }
    std::vector<int> held;
    for (int i = 0; i < 1100; ++i) { int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC); if (fd < 0) break; held.push_back(fd); }
    auto release = [&] { for (int fd : held) ::close(fd); held.clear(); };
    if (held.empty() || held.back() < 1024) { release(); SUCCEED("this environment does not allow more than 1024 descriptors"); return; }

    std::string name = "yeet-review-highfd-" + std::to_string(::getpid());
    auto server = UnixSocket::listenOnAbstract(name);
    REQUIRE(server->_fd > 1023);
    REQUIRE(server->acceptTimeoutMs(50) == nullptr);              // nothing pending: nil, and no abort
    auto client = UnixSocket::connectAbstract(name);
    auto served = server->acceptTimeoutMs(2000);
    REQUIRE(served != nullptr);
    client->close(); served->close(); server->close();

    std::string dir = "/tmp/yeet_review_watch_" + std::to_string(::getpid());
    REQUIRE(::mkdir(dir.c_str(), 0700) == 0);
    auto w = FileWatcher::watch(dir);
    REQUIRE(w->_fd > 1023);
    REQUIRE(w->nextTimeoutMs(50) == nullptr);                     // no event yet: nil, and no abort
    { int fd = ::open((dir + "/f").c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600); REQUIRE(fd >= 0); ::close(fd); }
    auto ev = w->nextTimeoutMs(2000);
    REQUIRE(ev != nullptr);
    w->close();
    ::unlink((dir + "/f").c_str()); ::rmdir(dir.c_str());
    release();
}
