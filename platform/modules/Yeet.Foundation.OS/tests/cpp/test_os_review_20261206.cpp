// Review of Yeet.Foundation.OS (F-1 … F-8). Each test failed before its fix.
// See the  adversarial review, "OS, Sandbox, Time".
#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"
#include <unistd.h>
#include <sys/stat.h>
#include <string>

using namespace ::Yeet::Foundation::OS;
using ::Yeet::Core::FilesystemException;
using ::Yeet::Core::FileNotFoundException;

namespace {
struct Scratch {
    std::string dir = File::makeTempDir();
    ~Scratch() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    std::string operator/(const std::string& name) const { return dir + "/" + name; }
};
std::string withNul(const std::string& a, const std::string& b) { std::string s = a; s.push_back('\0'); s += b; return s; }
}

// ── F-1: questions answer false, actions raise FilesystemException — never a native exception ──
TEST_CASE("F-1: a path that cannot be examined is 'no', not a native exception", "[os][review]") {
    Scratch s;
    std::string loop = s / "loop"; REQUIRE(::symlink("loop", loop.c_str()) == 0);
    std::string longName = s / std::string(5000, 'a');
    for (const std::string& p : { loop, longName }) {
        REQUIRE_FALSE(File::exists(p));
        REQUIRE_FALSE(Path::exists(p));
        REQUIRE_FALSE(Path::isFile(p));
        REQUIRE_FALSE(Path::isDirectory(p));
        REQUIRE_FALSE(OS::isDirectory(p));
        REQUIRE_THROWS_AS(Path::normalize(p), FilesystemException);
        REQUIRE_THROWS_AS(File::createDirectory(p), FilesystemException);
        REQUIRE_THROWS_AS(File::list(p), FilesystemException);
        REQUIRE_THROWS_AS(OS::listDir(p), FilesystemException);
        REQUIRE_THROWS_AS(OS::fileSize(p), FilesystemException);
        REQUIRE_THROWS_AS(OS::setCurrentDirectory(p), FilesystemException);
    }
    REQUIRE_THROWS_AS(File::readAll(s.dir), FilesystemException);          // a directory
    REQUIRE_THROWS_AS(File::open(s.dir), FilesystemException);
    REQUIRE_THROWS_AS(OS::fileSize(s.dir), FilesystemException);
    REQUIRE_THROWS_AS(File::list(s / "missing"), FilesystemException);
}

// ── F-2: a NUL in a path ───────────────────────────────────────────────────────────────────
TEST_CASE("F-2: a path with a NUL is refused, not cut short", "[os][review]") {
    Scratch s;
    File::write_toFile("secret", s / "notes.txt");
    const std::string p = withNul(s / "notes.txt", ".png");               // the kernel would open notes.txt
    REQUIRE_FALSE(File::exists(p));
    REQUIRE_FALSE(Path::exists(p));
    REQUIRE_THROWS_AS(File::readAll(p), FilesystemException);
    REQUIRE_THROWS_AS(File::open(p), FilesystemException);
    REQUIRE_THROWS_AS(File::openForWriting(p), FilesystemException);
    REQUIRE_THROWS_AS(File::write_toFile("x", p), FilesystemException);
    REQUIRE_THROWS_AS(File::write_toFileAtomically("x", p), FilesystemException);
    REQUIRE_THROWS_AS(File::delete_file(p), FilesystemException);
    REQUIRE_THROWS_AS(File::stat(p), FilesystemException);
    REQUIRE_THROWS_AS(OS::copyFile(p, s / "copy"), FilesystemException);
    REQUIRE_THROWS_AS(OS::moveFile(s / "notes.txt", p), FilesystemException);
    REQUIRE_THROWS_AS(OS::mkdir(withNul(s / "d", "x")), FilesystemException);
    REQUIRE(File::readAll(s / "notes.txt") == "secret");                  // untouched
    REQUIRE_THROWS_AS(Process::command({ "echo", withNul("a", "b") }), FilesystemException);
}
TEST_CASE("F-2: root:contains: does not let a NUL hide a symlink that leaves the root", "[os][review]") {
    Scratch s;
    std::string root = s / "root"; OS::mkdir(root);
    REQUIRE(::symlink("/etc", (root + "/link").c_str()) == 0);
    REQUIRE_FALSE(Path::contains(root, "link"));                           // the plain case was already right
    REQUIRE_FALSE(Path::contains(root, withNul("link", "")));              // was true: the walk saw "link\0", the kernel "link"
    REQUIRE_FALSE(Path::contains(root, withNul("link", "/x")));
    REQUIRE_FALSE(Path::contains(root, withNul("..", "x")));
    REQUIRE(Path::contains(root, "plain.txt"));
}

// ── F-3: a write that did not happen says so ───────────────────────────────────────────────
TEST_CASE("F-3: opening for writing where it cannot be done raises", "[os][review]") {
    Scratch s;
    REQUIRE_THROWS_AS(File::openForWriting(s / "no/such/dir/f.txt"), FilesystemException);   // was a handle that swallowed writes
    REQUIRE_THROWS_AS(File::openForAppending(s / "no/such/dir/f.txt"), FilesystemException);
}
TEST_CASE("F-3: text written to a handle that cannot take it raises", "[os][review]") {
    Scratch s;
    File::write_toFile("original", s / "ro.txt");
    auto f = File::open(s / "ro.txt");                                    // a read handle
    REQUIRE_THROWS_AS(f->write("CHANGED"), FilesystemException);
    REQUIRE_THROWS_AS(f->writeLine("CHANGED"), FilesystemException);
    REQUIRE_THROWS_AS(f->append("CHANGED"), FilesystemException);
    f->close();
    REQUIRE(File::readAll(s / "ro.txt") == "original");
    if (::access("/dev/full", W_OK) == 0) {                                // a device that is always full
        auto full = File::openForWriting("/dev/full");
        REQUIRE_THROWS_AS(full->write("data"), FilesystemException);
        REQUIRE_THROWS_AS(File::write_toFile("data", "/dev/full"), FilesystemException);
        REQUIRE_THROWS_AS(OS::write_toFile("data", "/dev/full"), FilesystemException);
    }
    auto ok = File::openForWriting(s / "ok.txt"); ok->write("a"); ok->writeLine("b"); ok->append("c"); ok->close();
    REQUIRE(File::readAll(s / "ok.txt") == "ab\nc");
}

// ── F-4: delete ───────────────────────────────────────────────────────────────────────────
TEST_CASE("F-4: delete: removes a dangling symlink and reports a non-empty directory properly", "[os][review]") {
    Scratch s;
    std::string dangling = s / "dangling"; REQUIRE(::symlink("/nonexistent-target", dangling.c_str()) == 0);
    REQUIRE_NOTHROW(File::delete_file(dangling));                          // was "File not found"
    struct stat st; REQUIRE(::lstat(dangling.c_str(), &st) != 0);
    OS::mkdir(s / "sub"); File::write_toFile("x", s / "sub/f");
    REQUIRE_THROWS_AS(File::delete_file(s / "sub"), FilesystemException);  // was a native filesystem_error
    REQUIRE_THROWS_AS(File::delete_file(s / "missing"), FileNotFoundException);
}

// ── F-5: readBytes ────────────────────────────────────────────────────────────────────────
TEST_CASE("F-5: readBytes: with a huge count reads what is there", "[os][review]") {
    Scratch s;
    File::write_toFile("12345678", s / "f");
    auto f = File::open(s / "f");
    ::Yeet::Core::Bytes b;
    REQUIRE_NOTHROW(b = f->readBytes(int64_t(1) << 40));                   // was std::bad_alloc
    REQUIRE(b._buf.size() == 8);
    REQUIRE(f->readBytes(10)._buf.empty());
}

// ── F-6: a program that cannot be started ─────────────────────────────────────────────────
TEST_CASE("F-6: a program that does not exist is an exception, not exit code 127", "[os][review]") {
    REQUIRE_THROWS_AS(Process::run({ "/no/such/program" }), FilesystemException);
    REQUIRE_THROWS_AS(Process::start({ "no-such-program-xyz" }), FilesystemException);
    REQUIRE_THROWS_AS(Process::runInDir({ "true" }, "/no/such/dir"), FilesystemException);   // was exit code 126
    std::string what;
    try { Process::run({ "/no/such/program" }); } catch (const FilesystemException& e) { what = e.what(); }
    REQUIRE(what.find("No such file or directory") != std::string::npos);
    auto real = Process::run({ "sh", "-c", "exit 127" });                  // a program that itself exits 127 still does
    REQUIRE(real._exitCode == 127);
    auto echo = Process::run({ "echo", "hi" });
    REQUIRE(echo._exitCode == 0);
    REQUIRE(echo._stdout.toString() == "hi\n");
    auto p = Process::command({ "true" }); p->setDirectory("/"); p->setEnvironment("K", "v");
    REQUIRE(p->execute()._exitCode == 0);
    REQUIRE_THROWS_AS(p->setEnvironment("A=B", "v"), FilesystemException);
}

// ── F-7: shell: returns the exit status ───────────────────────────────────────────────────
TEST_CASE("F-7: shell: returns the command's exit status", "[os][review]") {
    REQUIRE(OS::shell("exit 3") == 3);                                     // was 768
    REQUIRE(OS::shell("true") == 0);
    REQUIRE(OS::shell("kill -9 $$") == 128 + 9);                           // was 9, the same as `exit 9`
}

// ── F-8: no signal to a pid that has been waited for ──────────────────────────────────────
TEST_CASE("F-8: signalling a process after wait does nothing", "[os][review]") {
    auto p = Process::start({ "true" });
    REQUIRE(p->wait() == 0);
    REQUIRE_NOTHROW(p->signalNumber(0));
    REQUIRE_NOTHROW(p->terminate());
    REQUIRE_FALSE(p->isRunning());
}


// ══ Second pass (G-1 … G-5) ═════════════════════════════════════════════════════════════
#include <sys/socket.h>
#include <thread>

TEST_CASE("G-1: moveFile: works across filesystems", "[os][review]") {
    Scratch s;
    struct stat a, b;
    if (::stat(s.dir.c_str(), &a) != 0 || ::stat("/dev/shm", &b) != 0 || a.st_dev == b.st_dev || ::access("/dev/shm", W_OK) != 0)
        SKIP("no second writable filesystem to move to");
    const std::string dst = "/dev/shm/yeet_review_move_" + std::to_string(::getpid());
    File::write_toFile("payload", s / "a");
    REQUIRE_NOTHROW(OS::moveFile(s / "a", dst));                   // was "Invalid cross-device link"
    REQUIRE(File::readAll(dst) == "payload");
    REQUIRE_FALSE(File::exists(s / "a"));
    ::unlink(dst.c_str());
    OS::mkdir(s / "tree/sub"); File::write_toFile("x", s / "tree/sub/f");
    const std::string ddst = dst + "_dir";
    REQUIRE_NOTHROW(OS::moveFile(s / "tree", ddst));
    REQUIRE(File::readAll(ddst + "/sub/f") == "x");
    REQUIRE_FALSE(File::exists(s / "tree"));
    std::error_code ec; std::filesystem::remove_all(ddst, ec);
}
TEST_CASE("G-2: copyFile: refuses a directory and leaves a self-copy alone", "[os][review]") {
    Scratch s;
    OS::mkdir(s / "d"); File::write_toFile("x", s / "d/inner");
    REQUIRE_THROWS_AS(OS::copyFile(s / "d", s / "d2"), FilesystemException);   // returned normally, having copied nothing
    REQUIRE_FALSE(File::exists(s / "d2"));
    File::write_toFile("payload", s / "b");
    REQUIRE_NOTHROW(OS::copyFile(s / "b", s / "b"));
    REQUIRE(File::readAll(s / "b") == "payload");
    OS::copyFile(s / "b", s / "c"); File::write_toFile("new", s / "b"); OS::copyFile(s / "b", s / "c");
    REQUIRE(File::readAll(s / "c") == "new");                      // overwrites, as before
}
TEST_CASE("G-3: --key=value and a negative value are options, not flags", "[os][review]") {
    Args eq = Args::parse({ "--count=5", "--name=a=b", "file" });
    REQUIRE(eq.option("--count") == "5");                          // was "": the token was a flag named "--count=5"
    REQUIRE(eq.intOption("--count", 10) == 5);
    REQUIRE(eq.option("--name") == "a=b");
    REQUIRE(eq.first() == "file");
    Args neg = Args::parse({ "--count", "-5", "--ratio", "-0.25", "-v", "--quiet" });
    REQUIRE(neg.intOption("--count", 10) == -5);                   // was 10, silently
    REQUIRE(neg.option("--ratio") == "-0.25");
    REQUIRE(neg.flag("-v"));
    REQUIRE(neg.flag("--quiet"));
    Args flags = Args::parse({ "--verbose", "-x", "--out", "path" });   // unchanged cases
    REQUIRE(flags.flag("--verbose"));
    REQUIRE(flags.flag("-x"));
    REQUIRE(flags.option("--out") == "path");
}
TEST_CASE("G-4: listenOnPath: does not delete a file that is not a socket", "[os][review]") {
    Scratch s;
    File::write_toFile("important", s / "important.txt");
    REQUIRE_THROWS_AS(UnixSocket::listenOnPath(s / "important.txt"), UnixSocketException);
    REQUIRE(File::readAll(s / "important.txt") == "important");    // it used to be unlinked
    auto first = UnixSocket::listenOnPath(s / "sock"); first->close();
    REQUIRE_NOTHROW(UnixSocket::listenOnPath(s / "sock"));         // a stale socket file is still cleared
}
TEST_CASE("G-5: UnixSocket reads are bounded by what arrives", "[os][review]") {
    {
        int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        auto sock = std::make_shared<UnixSocket>(); sock->_fd = sp[0]; sock->_connected = true;
        REQUIRE(::write(sp[1], "abc", 3) == 3); ::close(sp[1]);
        REQUIRE_THROWS_AS(sock->readBytes(int64_t(1) << 40), UnixSocketException);   // was std::bad_alloc before a byte was read
    }
    {
        int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        auto sock = std::make_shared<UnixSocket>(); sock->_fd = sp[0]; sock->_connected = true;
        std::thread feeder([&] { std::string chunk(1 << 16, 'x'); for (int i = 0; i < 40; ++i) if (::send(sp[1], chunk.data(), chunk.size(), MSG_NOSIGNAL) < 0) break; ::close(sp[1]); });
        REQUIRE_THROWS_AS(sock->readLine(), UnixSocketException);  // was a 2.6 MiB "line"
        sock->close();
        feeder.join();
    }
    {
        int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        auto sock = std::make_shared<UnixSocket>(); sock->_fd = sp[0]; sock->_connected = true;
        REQUIRE(::write(sp[1], "hello\r\nworld\n12345", 18) == 18); ::close(sp[1]);
        REQUIRE(sock->readLine() == "hello");
        REQUIRE(sock->readLine() == "world");
        REQUIRE(sock->readBytes(5).toString() == "12345");
    }
}

// ── B-9: a timeout past ~292 years overflowed the
//    deadline into the past, so "wait as long as it takes" (Int.max) timed out at once ──
#include <chrono>
#include <climits>
TEST_CASE("B-9: acceptTimeoutMs: with a huge timeout waits for the connection", "[os][review]") {
    Scratch s;
    auto listener = UnixSocket::listenOnPath(s / "sock");
    for (int64_t timeout : { (int64_t)INT64_MAX, (int64_t)10000000000000LL }) {
        std::thread client([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            auto c = UnixSocket::connectPath(s / "sock");
        });
        auto t0 = std::chrono::steady_clock::now();
        auto got = listener->acceptTimeoutMs(timeout);
        auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        client.join();
        CHECK(got != nullptr);                    // was nil, returned at once
        CHECK(waited >= 100);
    }
    CHECK(listener->acceptTimeoutMs(-5) == nullptr);          // negative is still "do not wait"
    CHECK(listener->acceptTimeoutMs(INT64_MIN) == nullptr);
}
