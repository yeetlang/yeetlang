// test_path.cpp — C++ unit tests for the Path class (yeet_foundation_os.h)
//
// Path is the lexical filesystem-path utility: join/basename/dirname/extension/
// stem/normalize plus the absolute/exists/isFile/isDirectory queries. Every Yeet
// program that manipulates paths routes through these std::filesystem wrappers,
// so their edge behaviour (trailing slashes, multi-dot extensions, absolute-rhs
// joins, .. normalisation) is what callers actually depend on.
//
// The lexical methods are deterministic and tested against fixed inputs; the
// queries (exists/isFile/isDirectory) are tested against temp entries created and
// removed within the test. Non-existent absolute bases are used for normalize so
// the result stays purely lexical (no symlink resolution of a real prefix).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <fstream>
#include <filesystem>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

// ── join ──────────────────────────────────────────────────────────────────────

TEST_CASE("Path::join — joins with a separator", "[path]") {
    REQUIRE(Path::join("a", "b")       == "a/b");
    REQUIRE(Path::join("dir/sub", "f") == "dir/sub/f");
}

TEST_CASE("Path::join — an existing trailing slash is not doubled", "[path]") {
    REQUIRE(Path::join("a/", "b") == "a/b");
}

TEST_CASE("Path::join — an absolute right-hand side replaces the left", "[path]") {
    // std::filesystem: path("/x") / "/y" yields "/y"
    REQUIRE(Path::join("/x", "/y") == "/y");
}

// ── basename / dirname ────────────────────────────────────────────────────────

TEST_CASE("Path::basename — returns the final component", "[path]") {
    REQUIRE(Path::basename("/a/b/c.txt") == "c.txt");
    REQUIRE(Path::basename("c.txt")      == "c.txt");
}

TEST_CASE("Path::basename — a trailing slash yields an empty name", "[path]") {
    REQUIRE(Path::basename("/a/b/") == "");
}

TEST_CASE("Path::dirname — returns the parent path", "[path]") {
    REQUIRE(Path::dirname("/a/b/c.txt") == "/a/b");
}

TEST_CASE("Path::dirname — a bare filename has an empty parent", "[path]") {
    REQUIRE(Path::dirname("c.txt") == "");
}

// ── extension / stem ──────────────────────────────────────────────────────────

TEST_CASE("Path::extension — returns the last extension with its dot", "[path]") {
    REQUIRE(Path::extension("file.txt")        == ".txt");
    REQUIRE(Path::extension("archive.tar.gz")  == ".gz");
}

TEST_CASE("Path::extension — no extension yields empty", "[path]") {
    REQUIRE(Path::extension("noext") == "");
}

TEST_CASE("Path::stem — filename without the final extension", "[path]") {
    REQUIRE(Path::stem("file.txt")       == "file");
    REQUIRE(Path::stem("archive.tar.gz") == "archive.tar");
}

// ── normalize ─────────────────────────────────────────────────────────────────

TEST_CASE("Path::normalize — collapses .. segments lexically", "[path]") {
    // non-existent absolute base -> purely lexical, no real-fs prefix to canonicalise
    REQUIRE(Path::normalize("/no_such_root_xyz/a/../b") == "/no_such_root_xyz/b");
}

TEST_CASE("Path::normalize — collapses . segments", "[path]") {
    REQUIRE(Path::normalize("/no_such_root_xyz/x/./y") == "/no_such_root_xyz/x/y");
}

// ── absolute ──────────────────────────────────────────────────────────────────

TEST_CASE("Path::absolute — an already-absolute path is returned as-is", "[path]") {
    REQUIRE(Path::absolute("/foo/bar") == "/foo/bar");
}

TEST_CASE("Path::absolute — a relative path becomes absolute", "[path]") {
    std::string r = Path::absolute("some/rel/path");
    REQUIRE_FALSE(r.empty());
    REQUIRE(r.front() == '/');                       // rooted
    REQUIRE(r.size() >= std::string("some/rel/path").size());
}

// ── exists / isFile / isDirectory ─────────────────────────────────────────────

TEST_CASE("Path queries — file, directory, and missing entries", "[path]") {
    namespace fs = std::filesystem;
    fs::path base = fs::temp_directory_path() / "yeet_path_test";
    fs::create_directories(base);
    fs::path file = base / "a_file.txt";
    {
        std::ofstream out(file);
        out << "hi";
    }

    REQUIRE(Path::exists(file.string()));
    REQUIRE(Path::isFile(file.string()));
    REQUIRE_FALSE(Path::isDirectory(file.string()));

    REQUIRE(Path::exists(base.string()));
    REQUIRE(Path::isDirectory(base.string()));
    REQUIRE_FALSE(Path::isFile(base.string()));

    fs::path missing = base / "not_here.txt";
    REQUIRE_FALSE(Path::exists(missing.string()));
    REQUIRE_FALSE(Path::isFile(missing.string()));
    REQUIRE_FALSE(Path::isDirectory(missing.string()));

    fs::remove_all(base);  // cleanup
}

// ── root:contains: ─────────────────────────────────────────────────
// The check a program runs before opening a path it did not write. A fixture
// under the temp dir: root/sub/f.txt, a sibling dir `outside`, and links of every
// kind that matter — pointing in, pointing out, dangling, chained, looping.

namespace {
struct ContainsFixture {
    std::filesystem::path base, root, outside;
    ContainsFixture() {
        namespace fs = std::filesystem;
        base = fs::temp_directory_path() / ("yeet_path_contains_" + std::to_string(::getpid()));
        fs::remove_all(base);
        root = base / "root"; outside = base / "outside";
        fs::create_directories(root / "sub");
        fs::create_directories(outside);
        { std::ofstream(root / "sub" / "f.txt") << "hi"; }
        { std::ofstream(outside / "secret") << "no"; }
        fs::create_directory_symlink("sub", root / "good");                 // in → in
        fs::create_directory_symlink("../outside", root / "evil");          // in → out (relative)
        fs::create_symlink(outside / "secret", root / "evilabs");           // in → out (absolute)
        fs::create_symlink("/no_such_dir_zzz/file", root / "dangling");     // in → out, target missing
        fs::create_symlink("evil/secret", root / "viaevil");                // link to a path through a link
        fs::create_directory_symlink("../../outside", root / "sub" / "up2"); // .. inside a link target
        fs::create_symlink("../outside/loop1", root / "loop2");             // loop2 → loop1 → loop2 …
        fs::create_symlink("../root/loop2", outside / "loop1");
        fs::create_directory_symlink("root", base / "rootlink");            // a root that is itself a link
    }
    ~ContainsFixture() { std::error_code ec; std::filesystem::remove_all(base, ec); }
    std::string r() const { return root.string(); }
};
}  // namespace

TEST_CASE("Path::contains — plain paths under the root, with . and .. that stay inside", "[path][b9]") {
    ContainsFixture f;
    CHECK(Path::contains(f.r(), "sub/f.txt"));
    CHECK(Path::contains(f.r(), "./sub/f.txt"));
    CHECK(Path::contains(f.r(), "sub/../sub/f.txt"));
    CHECK(Path::contains(f.r(), "sub/"));
    CHECK(Path::contains(f.r(), ""));                       // the root itself
    CHECK(Path::contains(f.r(), "."));
    CHECK(Path::contains(f.r(), "not/created/yet.txt"));   // a path about to be written
}

TEST_CASE("Path::contains — a .. that climbs out is false, even if it climbs back in elsewhere", "[path][b9]") {
    ContainsFixture f;
    CHECK_FALSE(Path::contains(f.r(), "../outside/secret"));
    CHECK_FALSE(Path::contains(f.r(), "sub/../../outside/secret"));
    CHECK_FALSE(Path::contains(f.r(), "a/b/../../../outside"));
    CHECK_FALSE(Path::contains(f.r(), "missing/../../outside"));  // .. through a component that doesn't exist
    CHECK(Path::contains(f.r(), "../root/sub/f.txt"));           // out and back in: the resolved path is inside
}

TEST_CASE("Path::contains — an absolute requested path is always false (owner decision)", "[path][b9]") {
    ContainsFixture f;
    CHECK_FALSE(Path::contains(f.r(), "/etc/passwd"));
    CHECK_FALSE(Path::contains(f.r(), (f.root / "sub" / "f.txt").string()));   // even one that is under the root
}

TEST_CASE("Path::contains — the check is on component boundaries", "[path][b9]") {
    ContainsFixture f;
    std::filesystem::create_directories(f.base / "root2" / "x");
    CHECK_FALSE(Path::contains(f.r(), "../root2/x"));         // "/…/root2" is not inside "/…/root"
    CHECK(Path::contains(f.r() + "/", "sub/f.txt"));          // a trailing slash on the root is fine
    CHECK(Path::contains(f.r() + "//", "sub/f.txt"));
}

TEST_CASE("Path::contains — symlinks are followed: in stays in, out is out, dangling and chained included", "[path][b9]") {
    ContainsFixture f;
    CHECK(Path::contains(f.r(), "good/f.txt"));              // link within the root
    CHECK_FALSE(Path::contains(f.r(), "evil/secret"));       // relative link out
    CHECK_FALSE(Path::contains(f.r(), "evil"));              // the link itself resolves outside
    CHECK_FALSE(Path::contains(f.r(), "evilabs"));           // absolute link out
    CHECK_FALSE(Path::contains(f.r(), "dangling"));          // target missing: still outside (a write would create it there)
    CHECK_FALSE(Path::contains(f.r(), "viaevil"));           // link → path through a link → out
    CHECK_FALSE(Path::contains(f.r(), "sub/up2/secret"));    // .. inside a link's target
    CHECK_FALSE(Path::contains(f.r(), "evil/../sub/f.txt")); // .. after a link goes to the TARGET's parent (kernel semantics)
    CHECK_FALSE(Path::contains(f.r(), "loop2"));             // a loop: false, not a hang
}

TEST_CASE("Path::contains — a relative root is taken against the current directory; a linked root is resolved", "[path][b9]") {
    namespace fs = std::filesystem;
    ContainsFixture f;
    const fs::path saved = fs::current_path();
    fs::current_path(f.base);
    CHECK(Path::contains("root", "sub/f.txt"));
    CHECK_FALSE(Path::contains("root", "../outside/secret"));
    CHECK(Path::contains("rootlink", "sub/f.txt"));          // the root itself is a link: both sides canonical
    CHECK_FALSE(Path::contains("rootlink", "evil/secret"));
    fs::current_path(saved);
    CHECK(Path::contains("/", "etc/passwd"));                 // everything is under "/"
}
