// test_sandbox.cpp — hermetic tests for the Sandbox module (yeet_system_sandbox.h).
//
// yeet-gate: no-asan — each case puts a forked child under setrlimit / seccomp / landlock, and the sanitizer runtime cannot map its own memory there ("Failed to mmap")
//
// Standalone harness rather than Catch2: every mechanism here is process-wide and
// irreversible, and one case (killSyscalls) verifies the process is KILLED by
// SIGSYS — so each check runs in its own forked child and the parent inspects the
// child's exit/termination status. That is awkward under Catch2's single-process
// runner and natural here. Build: see tests/CMakeLists.txt (test_sandbox), or
//   g++ -std=c++17 test_sandbox.cpp ../yeet_system_sandbox.cpp -I.. -o test_sandbox

#include "yeet_system_sandbox.h"

#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdlib>        // mkdtemp (Landlock tests)
#include <string>
#include <functional>
#include <unistd.h>
#include <fcntl.h>        // open, O_* (Landlock tests)
#include <sys/syscall.h>   // syscall(), __NR_* (x32 bypass test)
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <sys/stat.h>     // mkdir (A4 thread test)
#include <thread>
#include <atomic>

using namespace ::Yeet::Core;
using namespace ::Yeet::System::Sandbox;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

// Run fn() in a forked child. Returns the child's exit code (0..255) for a normal
// exit, or 256+signo if it was terminated by a signal.
static int run_child(std::function<int()> fn) {
    pid_t pid = fork();
    if (pid == 0) _exit(fn());
    int st = 0; waitpid(pid, &st, 0);
    if (WIFEXITED(st))   return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 256 + WTERMSIG(st);
    return -1;
}

// Read a single hex/int field out of /proc/self/status.
static long long status_field(const char* key) {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return -1;
    char line[256]; long long val = -1;
    size_t klen = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, klen) == 0) { val = strtoll(line + klen, nullptr, 16); break; }
    }
    fclose(f);
    return val;
}

// ── individual mechanism checks (run inside a child; return 0 on success) ──────

static int c_noNewPrivs() {
    try { Sandbox::noNewPrivs(); } catch (...) { return 1; }
    return status_field("NoNewPrivs:\t") == 1 ? 0 : 2;
}

static int c_limitOpenFiles() {
    try { Sandbox::limitOpenFiles(8); } catch (...) { return 1; }
    int n = 0, fd;
    while ((fd = dup(2)) >= 0 && n < 1000) ++n;
    return errno == EMFILE ? 0 : 2;     // ceiling actually bit
}

static int c_limitFileSize() {
    signal(SIGXFSZ, SIG_IGN);           // observe EFBIG instead of dying
    try { Sandbox::limitFileSizeBytes(16); } catch (...) { return 1; }
    FILE* f = tmpfile(); if (!f) return 2;
    int fd = fileno(f);
    char buf[8]; memset(buf, 'x', sizeof(buf));
    for (int i = 0; i < 100; ++i) {
        if (write(fd, buf, sizeof(buf)) < 0) { fclose(f); return errno == EFBIG ? 0 : 3; }
    }
    fclose(f); return 4;                 // never hit the limit
}

static int c_denySyscalls() {
    try { Sandbox::denySyscalls("socket"); } catch (...) { return 1; }
    if (socket(AF_INET, SOCK_STREAM, 0) >= 0) return 2;   // should have failed
    if (errno != EPERM) return 3;
    if (write(2, "", 0) != 0) return 4;                   // unrelated calls still work
    return 0;
}

// SBX-1: the terminal-program syscalls (ioctl / select / pselect6 / setsid /
// setpgid / getpgid) are nameable and route into a real filter. All six must
// resolve (no "unknown name"), and a denied one must then be refused with EPERM.
static int c_denySyscalls_terminalNames() {
    try { Sandbox::denySyscalls("ioctl, select, pselect6, setsid, setpgid, getpgid"); }
    catch (...) { return 1; }                             // a name that didn't resolve would throw
    if (setpgid(0, 0) == 0) return 2;                     // a denied syscall must now fail
    if (errno != EPERM)     return 3;
    if (getpgid(0) >= 0)    return 4;
    if (errno != EPERM)     return 5;
    if (write(2, "", 0) != 0) return 6;                   // an unrelated call still works
    return 0;
}

// allowSyscalls: a default-DENY allowlist. Only the named syscalls run; a call
// that was NOT named (socket) fails with EPERM, while a named one (write) works.
// The named set is just what this tight reporting path needs plus exit_group so
// run_child's _exit can return cleanly.
static int c_allowSyscalls() {
    try { Sandbox::allowSyscalls("write,exit_group"); } catch (...) { return 1; }
    if (write(2, "", 0) != 0) return 4;                   // a named (allowed) call works
    if (socket(AF_INET, SOCK_STREAM, 0) >= 0) return 2;   // a non-named call must fail
    if (errno != EPERM) return 3;
    return 0;
}

static int c_denySyscalls_listFormats() {
    // comma- and space-separated, several names at once
    try { Sandbox::denySyscalls("socket, connect mkdir"); } catch (...) { return 1; }
    if (socket(AF_INET, SOCK_STREAM, 0) >= 0) return 2;
    return errno == EPERM ? 0 : 3;
}

static int c_killSyscalls() {
    Sandbox::killSyscalls("socket");
    socket(AF_INET, SOCK_STREAM, 0);     // expected to be killed (SIGSYS) right here
    return 0;                            // reaching this line means it was NOT killed
}

static int c_dropAllCapabilities() {
    try { Sandbox::dropAllCapabilities(); } catch (...) { return 1; }
    return status_field("CapEff:\t") == 0 ? 0 : 2;
}


// the filter must cover a thread that ALREADY EXISTS when it is installed.
// prctl(PR_SET_SECCOMP) was per-thread, so a worker spawned before denySyscalls:
// kept making the denied call. With seccomp(2)+TSYNC the pre-existing thread is
// filtered too: its mkdir must fail with EPERM.
static int c_denySyscalls_coversExistingThreads() {
    std::atomic<int> phase{0};
    std::atomic<int> worker_errno{0};
    std::atomic<bool> worker_ok{false};
    std::thread worker([&]{
        while (phase.load() == 0) { }                      // spin until the filter is installed
        int r = ::mkdir("/tmp/yeet_a4_worker_dir_should_not_exist", 0700);
        worker_ok.store(r == 0);
        worker_errno.store(r == 0 ? 0 : errno);
    });
    try { Sandbox::denySyscalls("mkdir, mkdirat"); } catch (...) { phase.store(1); worker.join(); return 1; }
    phase.store(1);
    worker.join();
    if (worker_ok.load()) { ::rmdir("/tmp/yeet_a4_worker_dir_should_not_exist"); return 2; }   // the hole
    return worker_errno.load() == EPERM ? 0 : 3;
}

// S-1: the x32 ABI bypass. A denylist keyed on x86-64 syscall numbers must not be
// slippable by re-entering a call under its x32 number (same AUDIT_ARCH_X86_64, but
// bit 0x40000000 set). After denySyscalls, any x32-numbered call must be KILLED by
// the filter — regardless of whether the kernel even supports x32 — not allowed
// through. The child issues getpid under the x32 bit and must die by SIGSYS;
// reaching the return means the filter let it past (the bug).
static int c_denySyscalls_x32Blocked() {
    try { Sandbox::denySyscalls("socket"); } catch (...) { return 1; }
    long rc = ::syscall((long)(0x40000000 | __NR_getpid));   // x32-numbered getpid
    (void)rc;
    return 0;   // survived == NOT killed == the bypass is open
}

// ── Landlock (restrictFilesystem) ──────────────────────────────────────────────
// Landlock is environment-dependent: a kernel may lack it, or have it disabled at
// boot. Probe the ABI directly so the enforcement cases SKIP (and the module's
// strict fail-closed raise is expected) rather than failing on such a kernel.
static bool landlock_available() {
    long abi = ::syscall(444 /*landlock_create_ruleset*/, (void*)nullptr, (size_t)0, (unsigned)1);
    return abi >= 1;
}

// A read-only grant must allow reading an existing file but deny creating a new one
// in the same tree (EACCES).
static int c_restrictFilesystem_readOnlyDenesWrite() {
    if (!landlock_available()) return 0;                 // skip on a no-Landlock kernel
    char dir[] = "/tmp/yeet_ll_ro_XXXXXX";
    if (!mkdtemp(dir)) return 10;
    std::string existing = std::string(dir) + "/data";
    { FILE* f = fopen(existing.c_str(), "w"); if (!f) return 11; fputs("hi", f); fclose(f); }

    try { Sandbox::restrictFilesystem(std::string(dir) + ":r"); } catch (...) { return 1; }

    int rfd = open(existing.c_str(), O_RDONLY);          // read of existing file: allowed
    if (rfd < 0) return 2;
    close(rfd);
    int wfd = open((std::string(dir) + "/new").c_str(), O_WRONLY | O_CREAT, 0600);
    if (wfd >= 0) { close(wfd); return 3; }              // creating a file must be denied
    return errno == EACCES ? 0 : 4;
}

// A read-write grant must allow creating a file in the tree (positive control).
static int c_restrictFilesystem_rwAllowsWrite() {
    if (!landlock_available()) return 0;                 // skip on a no-Landlock kernel
    char dir[] = "/tmp/yeet_ll_rw_XXXXXX";
    if (!mkdtemp(dir)) return 10;
    try { Sandbox::restrictFilesystem(std::string(dir) + ":rw"); } catch (...) { return 1; }
    int wfd = open((std::string(dir) + "/new").c_str(), O_WRONLY | O_CREAT, 0600);
    if (wfd < 0) return 2;                               // the grant should allow this
    close(wfd);
    return 0;
}

// Access outside every granted tree is denied even for reads.
static int c_restrictFilesystem_deniesOutside() {
    if (!landlock_available()) return 0;                 // skip on a no-Landlock kernel
    char dir[] = "/tmp/yeet_ll_out_XXXXXX";
    if (!mkdtemp(dir)) return 10;
    try { Sandbox::restrictFilesystem(std::string(dir) + ":rw"); } catch (...) { return 1; }
    int fd = open("/etc/hostname", O_RDONLY);            // outside the only granted tree
    if (fd >= 0) { close(fd); return 2; }               // must be denied
    return errno == EACCES ? 0 : 3;
}

int main() {
    CHECK(run_child(c_noNewPrivs)            == 0);
    CHECK(run_child(c_limitOpenFiles)        == 0);
    CHECK(run_child(c_limitFileSize)         == 0);
    CHECK(run_child(c_denySyscalls)          == 0);
    CHECK(run_child(c_allowSyscalls)         == 0);
    CHECK(run_child(c_denySyscalls_listFormats) == 0);
    CHECK(run_child(c_denySyscalls_terminalNames) == 0);           // SBX-1: terminal syscalls nameable
    CHECK(run_child(c_denySyscalls_coversExistingThreads) == 0);   //
    CHECK(run_child(c_denySyscalls_x32Blocked) == 256 + SIGSYS);   // S-1: x32 bypass closed
    CHECK(run_child(c_killSyscalls)          == 256 + SIGSYS);   // killed, not exited
    CHECK(run_child(c_dropAllCapabilities)   == 0);

    // setrlimit-backed calls we don't force to fire: confirm the limit is accepted.
    CHECK(run_child([]{ try { Sandbox::limitMemoryBytes(1LL << 32); } catch (...) { return 1; } return 0; }) == 0);
    CHECK(run_child([]{ try { Sandbox::limitCpuSeconds(3600);       } catch (...) { return 1; } return 0; }) == 0);
    CHECK(run_child([]{ try { Sandbox::limitProcesses(4096);        } catch (...) { return 1; } return 0; }) == 0);

    // malformed arguments raise rather than silently installing nothing.
    { bool threw = false; try { Sandbox::denySyscalls("notarealsyscall"); }
      catch (const Exception&) { threw = true; } CHECK(threw); }
    { bool threw = false; try { Sandbox::killSyscalls("   "); }
      catch (const Exception&) { threw = true; } CHECK(threw); }

    // Landlock filesystem confinement. Enforcement cases skip internally on a
    // kernel without Landlock; the parse checks below hold on every kernel.
    if (!landlock_available())
        fprintf(stderr, "note: Landlock unavailable on this kernel — enforcement cases skipped\n");
    CHECK(run_child(c_restrictFilesystem_readOnlyDenesWrite) == 0);
    CHECK(run_child(c_restrictFilesystem_rwAllowsWrite)      == 0);
    CHECK(run_child(c_restrictFilesystem_deniesOutside)      == 0);

    // malformed specs raise during parsing, before any kernel call — so these hold
    // regardless of whether the kernel has Landlock, and leave the process unconfined.
    { bool threw = false; try { Sandbox::restrictFilesystem("/tmp"); }        // no :modes
      catch (const Exception&) { threw = true; } CHECK(threw); }
    { bool threw = false; try { Sandbox::restrictFilesystem("/tmp:q"); }      // bad mode letter
      catch (const Exception&) { threw = true; } CHECK(threw); }
    { bool threw = false; try { Sandbox::restrictFilesystem("   "); }         // empty
      catch (const Exception&) { threw = true; } CHECK(threw); }

    if (g_failures == 0) { printf("ALL SANDBOX TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_failures);
    return 1;
}
