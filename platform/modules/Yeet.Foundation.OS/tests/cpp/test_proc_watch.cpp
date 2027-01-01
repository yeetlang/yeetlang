// test_proc_watch.cpp — PROC-3 (System introspection) + FS-6 (FileWatcher).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

// ── PROC-3: System ──────────────────────────────────────────────────────────
TEST_CASE("System: process identity", "[os][proc]") {
    REQUIRE(System::pid() == (int64_t)::getpid());
    REQUIRE(System::parentPid() > 0);
    REQUIRE(System::userId() >= 0);
    REQUIRE(System::groupId() >= 0);
    REQUIRE(System::isRoot() == (System::userId() == 0 ? true : System::isRoot()));  // self-consistent
}

TEST_CASE("System: machine facts are sane", "[os][proc]") {
    REQUIRE(System::cpuCount() >= 1);
    REQUIRE(System::totalMemory() > 0);
    REQUIRE(System::freeMemory() > 0);
    REQUIRE(System::freeMemory() <= System::totalMemory());
    REQUIRE(System::uptimeSeconds() > 0);
    REQUIRE(System::loadAverage1m() >= 0.0);
    REQUIRE(System::hostName().size() > 0);
}

TEST_CASE("System: process listing includes us", "[os][proc]") {
    auto pids = System::processIds();
    REQUIRE(pids.size() >= 1);
    std::string me = std::to_string(System::pid());
    bool found = false;
    for (auto& p : pids) if (p == me) found = true;
    REQUIRE(found);
    REQUIRE(System::processName(System::pid()).size() > 0);   // our own comm
}

// ── FS-6: FileWatcher ───────────────────────────────────────────────────────
static std::vector<WatchEventPtr> drain(FileWatcherPtr w, int budgetMs) {
    std::vector<WatchEventPtr> evs;
    int b = budgetMs;
    for (;;) { auto e = w->nextTimeoutMs(b); if (!e) break; evs.push_back(e); b = 250; }
    return evs;
}
static bool has(const std::vector<WatchEventPtr>& evs, const std::string& kind, const std::string& name) {
    for (auto& e : evs) if (e->kind() == kind && e->name() == name) return true;
    return false;
}

TEST_CASE("FileWatcher reports create / modify / delete", "[os][fs6]") {
    char dir[] = "/tmp/yeet_watch_XXXXXX";
    REQUIRE(::mkdtemp(dir) != nullptr);
    auto w = FileWatcher::watch(dir);
    REQUIRE(w != nullptr);

    std::string file = std::string(dir) + "/a.txt";

    // create
    { FILE* f = ::fopen(file.c_str(), "w"); REQUIRE(f); ::fputs("hi", f); ::fclose(f); }
    auto e1 = drain(w, 2000);
    REQUIRE(has(e1, "created", "a.txt"));

    // modify
    { FILE* f = ::fopen(file.c_str(), "a"); REQUIRE(f); ::fputs("more", f); ::fclose(f); }
    auto e2 = drain(w, 2000);
    REQUIRE(has(e2, "modified", "a.txt"));

    // delete
    ::remove(file.c_str());
    auto e3 = drain(w, 2000);
    REQUIRE(has(e3, "deleted", "a.txt"));

    w->close();
    ::rmdir(dir);
}

TEST_CASE("FileWatcher.watch on a nonexistent path throws FilesystemException naming the path", "[os][fs6]") {
    // null-safety follow-up 5: watch is NonNull<FileWatcher>; a path that cannot be watched throws
    STATIC_REQUIRE(::std::is_same_v<decltype(FileWatcher::watch("")), ::Yeet::Core::NonNull<FileWatcher>>);
    REQUIRE_THROWS_AS(FileWatcher::watch("/tmp/yeet-no-such-dir-98765"), ::Yeet::Core::FilesystemException);
    REQUIRE_THROWS_WITH(FileWatcher::watch("/tmp/yeet-no-such-dir-98765"),
                        Catch::Matchers::ContainsSubstring("/tmp/yeet-no-such-dir-98765"));
}

TEST_CASE("FileWatcher.nextTimeoutMs returns nil when idle", "[os][fs6]") {
    char dir[] = "/tmp/yeet_watch_idle_XXXXXX";
    REQUIRE(::mkdtemp(dir) != nullptr);
    auto w = FileWatcher::watch(dir);
    REQUIRE(w != nullptr);
    REQUIRE(w->nextTimeoutMs(200) == nullptr);   // nothing happened
    w->close();
    ::rmdir(dir);
}
