// yeet_system_sandbox.cpp — RT-5 process self-hardening (Linux/x86-64).
//
// Implemented against raw kernel interfaces so the module pulls in no third-party
// libraries (no libseccomp, no libcap, no liblandlock): prctl(2), setrlimit(2),
// seccomp-BPF, the capset(2) syscall, and landlock(2). The seccomp filter pins
// AUDIT_ARCH_X86_64 and the syscall table is x86-64; porting to another
// architecture means revisiting both the arch guard and the syscall table.
// (Landlock is path-based and arch-independent, so it needs no such revisit.)
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_system_sandbox.h"

#include <vector>
#include <string>
#include <utility>          // pair
#include <unordered_map>
#include <cstring>
#include <cerrno>
#include <cstddef>          // offsetof
#include <cstdint>
#include <unistd.h>
#include <fcntl.h>          // open, O_PATH (Landlock path handles)
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <linux/seccomp.h>
#include <linux/filter.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <atomic>
#include <csignal>
#include <ctime>
#include <dirent.h>
#include <mutex>
#include <set>
#include <fstream>
#include <cstdlib>

namespace Yeet::System::Sandbox {

// ── Landlock UAPI (defined inline) ───────────────────────────────────────────
// Like the rest of this module, Landlock is driven through raw syscalls with no
// third-party library, and its UAPI is defined here rather than pulled from
// <linux/landlock.h> so the build is immune to header-version skew (an older
// landlock.h lacks the newer access bits and the handled_access_net field).
// x86-64 syscall numbers (landlock arrived in Linux 5.13).
#ifndef __NR_landlock_create_ruleset
#  define __NR_landlock_create_ruleset 444
#endif
#ifndef __NR_landlock_add_rule
#  define __NR_landlock_add_rule 445
#endif
#ifndef __NR_landlock_restrict_self
#  define __NR_landlock_restrict_self 446
#endif
namespace {
struct ll_ruleset_attr { uint64_t handled_access_fs; uint64_t handled_access_net; };
struct ll_path_beneath_attr { uint64_t allowed_access; int32_t parent_fd; } __attribute__((packed));
constexpr int      LL_RULE_PATH_BENEATH      = 1;
constexpr uint32_t LL_CREATE_RULESET_VERSION = 1u << 0;
// Filesystem access rights. The base set is ABI v1; TRUNCATE is v3. REFER (v2) and
// IOCTL_DEV (v5) are deliberately left unhandled: not handling REFER gives the
// conservative default (cross-directory rename/link denied), and ioctl-on-devices
// is outside the r/w/x model.
constexpr uint64_t LL_FS_EXECUTE     = 1ull << 0;
constexpr uint64_t LL_FS_WRITE_FILE  = 1ull << 1;
constexpr uint64_t LL_FS_READ_FILE   = 1ull << 2;
constexpr uint64_t LL_FS_READ_DIR    = 1ull << 3;
constexpr uint64_t LL_FS_REMOVE_DIR  = 1ull << 4;
constexpr uint64_t LL_FS_REMOVE_FILE = 1ull << 5;
constexpr uint64_t LL_FS_MAKE_CHAR   = 1ull << 6;
constexpr uint64_t LL_FS_MAKE_DIR    = 1ull << 7;
constexpr uint64_t LL_FS_MAKE_REG    = 1ull << 8;
constexpr uint64_t LL_FS_MAKE_SOCK   = 1ull << 9;
constexpr uint64_t LL_FS_MAKE_FIFO   = 1ull << 10;
constexpr uint64_t LL_FS_MAKE_BLOCK  = 1ull << 11;
constexpr uint64_t LL_FS_MAKE_SYM    = 1ull << 12;
constexpr uint64_t LL_FS_TRUNCATE    = 1ull << 14;   // ABI v3
}  // namespace

// ── syscall name → x86-64 number ─────────────────────────────────────────────
// A curated set of the syscalls worth restricting (network, exec, process
// creation, filesystem mutation, privilege changes, tracing, module/system
// control). Numbers come from <sys/syscall.h> so they track the build's headers.
// The newest few are #ifdef-guarded so the table still compiles on older headers.
static const ::std::unordered_map<::std::string, int>& syscall_table_() {
    static const ::std::unordered_map<::std::string, int> m = {
        // network
        {"socket", __NR_socket}, {"connect", __NR_connect}, {"accept", __NR_accept},
        {"accept4", __NR_accept4}, {"bind", __NR_bind}, {"listen", __NR_listen},
        {"sendto", __NR_sendto}, {"recvfrom", __NR_recvfrom}, {"sendmsg", __NR_sendmsg},
        {"recvmsg", __NR_recvmsg}, {"socketpair", __NR_socketpair},
        {"setsockopt", __NR_setsockopt}, {"getsockopt", __NR_getsockopt},
        {"shutdown", __NR_shutdown},
        // exec / process creation
        {"execve", __NR_execve}, {"execveat", __NR_execveat}, {"fork", __NR_fork},
        {"vfork", __NR_vfork}, {"clone", __NR_clone},
        {"kill", __NR_kill}, {"tkill", __NR_tkill}, {"tgkill", __NR_tgkill},
        {"ptrace", __NR_ptrace},
        // process group / session control — a TUI that runs children, or hands off a
        // terminal, needs these (SBX-1; Process._launch uses setpgid, a pty child setsid)
        {"setsid", __NR_setsid}, {"setpgid", __NR_setpgid}, {"getpgid", __NR_getpgid},
        {"process_vm_readv", __NR_process_vm_readv},
        {"process_vm_writev", __NR_process_vm_writev},
        // filesystem mutation
        {"open", __NR_open}, {"openat", __NR_openat}, {"creat", __NR_creat},
        {"unlink", __NR_unlink}, {"unlinkat", __NR_unlinkat},
        {"rename", __NR_rename}, {"renameat", __NR_renameat},
        {"mkdir", __NR_mkdir}, {"mkdirat", __NR_mkdirat},
        {"rmdir", __NR_rmdir}, {"link", __NR_link}, {"linkat", __NR_linkat},
        {"symlink", __NR_symlink}, {"symlinkat", __NR_symlinkat},
        {"chmod", __NR_chmod}, {"fchmod", __NR_fchmod}, {"fchmodat", __NR_fchmodat},
        {"chown", __NR_chown}, {"fchown", __NR_fchown}, {"lchown", __NR_lchown},
        {"fchownat", __NR_fchownat}, {"truncate", __NR_truncate},
        {"mount", __NR_mount}, {"umount2", __NR_umount2},
        {"pivot_root", __NR_pivot_root}, {"chroot", __NR_chroot},
        // privilege
        {"setuid", __NR_setuid}, {"setgid", __NR_setgid},
        {"setreuid", __NR_setreuid}, {"setregid", __NR_setregid},
        {"setresuid", __NR_setresuid}, {"setresgid", __NR_setresgid},
        {"setfsuid", __NR_setfsuid}, {"setfsgid", __NR_setfsgid},
        {"capset", __NR_capset},
        // memory protection
        {"mprotect", __NR_mprotect}, {"mmap", __NR_mmap}, {"mremap", __NR_mremap},
        // module / system control
        {"init_module", __NR_init_module}, {"finit_module", __NR_finit_module},
        {"delete_module", __NR_delete_module}, {"reboot", __NR_reboot},
        {"kexec_load", __NR_kexec_load}, {"settimeofday", __NR_settimeofday},
        {"clock_settime", __NR_clock_settime}, {"swapon", __NR_swapon},
        {"swapoff", __NR_swapoff},
#ifdef __NR_clone3
        {"clone3", __NR_clone3},
#endif
#ifdef __NR_renameat2
        {"renameat2", __NR_renameat2},
#endif
#ifdef __NR_openat2
        {"openat2", __NR_openat2},
#endif
        // Benign / baseline syscalls — not worth denying, but an allowSyscalls
        // allowlist must be able to name them (and the Yeet runtime needs most of
        // them to stay alive once a default-DENY filter is in force): I/O on
        // already-open descriptors, memory management, synchronisation, time,
        // signal handling, and process exit.
        {"read", __NR_read}, {"write", __NR_write}, {"readv", __NR_readv},
        {"writev", __NR_writev}, {"pread64", __NR_pread64}, {"pwrite64", __NR_pwrite64},
        {"close", __NR_close}, {"lseek", __NR_lseek}, {"fstat", __NR_fstat},
        {"fcntl", __NR_fcntl}, {"poll", __NR_poll}, {"ppoll", __NR_ppoll},
        // SBX-1: a terminal program allow-listing syscalls needs these — ioctl drives
        // termios (raw mode via TCGETS/TCSETS, size via TIOCGWINSZ), and select/pselect6
        // back ConsoleInputStream readByteTimeout:. tcgetattr/tcsetattr are ioctl wrappers.
        {"ioctl", __NR_ioctl}, {"select", __NR_select}, {"pselect6", __NR_pselect6},
        {"epoll_wait", __NR_epoll_wait}, {"epoll_ctl", __NR_epoll_ctl},
        {"epoll_create1", __NR_epoll_create1}, {"dup", __NR_dup}, {"dup2", __NR_dup2},
        {"pipe2", __NR_pipe2}, {"eventfd2", __NR_eventfd2},
        {"munmap", __NR_munmap}, {"brk", __NR_brk}, {"madvise", __NR_madvise},
        {"futex", __NR_futex}, {"sched_yield", __NR_sched_yield},
        {"sched_getaffinity", __NR_sched_getaffinity},
        {"nanosleep", __NR_nanosleep}, {"clock_nanosleep", __NR_clock_nanosleep},
        {"clock_gettime", __NR_clock_gettime}, {"gettimeofday", __NR_gettimeofday},
        {"rt_sigaction", __NR_rt_sigaction}, {"rt_sigprocmask", __NR_rt_sigprocmask},
        {"rt_sigreturn", __NR_rt_sigreturn}, {"sigaltstack", __NR_sigaltstack},
        {"getpid", __NR_getpid}, {"gettid", __NR_gettid}, {"getrandom", __NR_getrandom},
        {"exit", __NR_exit}, {"exit_group", __NR_exit_group},
        {"restart_syscall", __NR_restart_syscall}, {"prlimit64", __NR_prlimit64},
        {"set_robust_list", __NR_set_robust_list},
#ifdef __NR_rseq
        {"rseq", __NR_rseq},
#endif
    };
    return m;
}

// ── seccomp filter builder ───────────────────────────────────────────────────
static sock_filter bpf_stmt_(unsigned short code, unsigned int k) {
    sock_filter f; f.code = code; f.jt = 0; f.jf = 0; f.k = k; return f;
}
static sock_filter bpf_jump_(unsigned short code, unsigned int k,
                             unsigned char jt, unsigned char jf) {
    sock_filter f; f.code = code; f.jt = jt; f.jf = jf; f.k = k; return f;
}

// Install a built BPF program on every thread of the process. Shared by the
// denylist and allowlist builders so the install path (and its TSYNC subtlety)
// has exactly one implementation.
// P2-16: fail-closed. A security primitive must not quietly do nothing — if the
// filter could not be applied, the caller may be about to run untrusted code with
// no sandbox, so every failure path raises rather than returning false. `what`
// names the public call for the message.
[[noreturn]] static void sandbox_fail_(const char* what, const ::std::string& why) {
    throw ::Yeet::Core::Exception("Sandbox." + ::std::string(what) + ": " + why
                                  + " — the sandbox was NOT applied");
}

static void install_filter_(::std::vector<sock_filter>& prog, const char* what) {
    struct sock_fprog fprog;
    fprog.len = (unsigned short)prog.size();
    fprog.filter = prog.data();

    // Unprivileged filter installation requires no-new-privs to be set first.
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        sandbox_fail_(what, ::std::string("could not set no-new-privs (") + ::std::strerror(errno) + ")");
    // prctl(PR_SET_SECCOMP) filters the CALLING THREAD only. A Yeet program
    // has other threads by the time it sandboxes itself — the ControlBus worker pool,
    // the reactor lanes, libcurl's resolvers — and every one of them kept running
    // unfiltered, so a subscribeAsync: body could mkdir/exec/connect at will. The
    // seccomp(2) syscall with SECCOMP_FILTER_FLAG_TSYNC applies the filter to every
    // thread of the process atomically, or fails (returning the TID of a thread it
    // could not synchronise — one with a different, incompatible filter) without
    // installing anything. A positive return is that failure; -1 is an ordinary
    // error (an old kernel without seccomp(2) falls back to the per-thread prctl,
    // which is still right for a single-threaded program).
    long rc = ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &fprog);
    if (rc == 0) return;
    if (rc > 0)                                   // a thread could not be synchronised
        sandbox_fail_(what, "a worker thread could not be synchronised for the seccomp filter");
    if (errno == ENOSYS) {                        // pre-3.17 kernel: no seccomp(2)
        if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &fprog, 0, 0) == 0) return;
        sandbox_fail_(what, ::std::string("the kernel refused the seccomp filter (") + ::std::strerror(errno) + ")");
    }
    sandbox_fail_(what, ::std::string("the kernel refused the seccomp filter (") + ::std::strerror(errno) + ")");
}

// Denylist: the named syscalls get `action` (EPERM or kill), everything else is
// allowed. Hardening — reduces this process's own surface.
static void install_seccomp_(const ::std::vector<int>& nrs, unsigned int action, const char* what) {
    ::std::vector<sock_filter> prog;
    // Validate the architecture first — a foreign ABI could smuggle a different
    // syscall under the same number, so refuse anything but x86-64 outright.
    prog.push_back(bpf_stmt_(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)));
    prog.push_back(bpf_jump_(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0));
    prog.push_back(bpf_stmt_(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    // Load the syscall number.
    prog.push_back(bpf_stmt_(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)));
    // The arch check above does NOT catch the x32 ABI: x32 syscalls still report
    // AUDIT_ARCH_X86_64 but carry bit 0x40000000 (__X32_SYSCALL_BIT) in the number,
    // so a denied call (e.g. execve) would slip through under its x32 number. Refuse
    // the whole x32 ABI, like an arch mismatch — if nr >= 0x40000000, kill.
    prog.push_back(bpf_jump_(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1));
    prog.push_back(bpf_stmt_(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    // Compare against each restricted call.
    for (int nr : nrs) {
        prog.push_back(bpf_jump_(BPF_JMP | BPF_JEQ | BPF_K, (unsigned int)nr, 0, 1));
        prog.push_back(bpf_stmt_(BPF_RET | BPF_K, action));
    }
    prog.push_back(bpf_stmt_(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    install_filter_(prog, what);
}

// Allowlist: the named syscalls are allowed, everything else gets `default_action`
// (EPERM). Default-deny is the only model that contains code you do not trust: a
// syscall the caller did not name — including one added in a future kernel — is
// refused. The caller must name EVERY syscall the process will make after this,
// the Yeet runtime's own included (memory, futex, time, the exit group, I/O on
// already-open fds, …); there is no hidden baseline, so nothing is permitted that
// was not asked for. Capture the set with strace on the real workload.
static void install_seccomp_allow_(const ::std::vector<int>& nrs, unsigned int default_action, const char* what) {
    ::std::vector<sock_filter> prog;
    prog.push_back(bpf_stmt_(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)));
    prog.push_back(bpf_jump_(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0));
    prog.push_back(bpf_stmt_(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    prog.push_back(bpf_stmt_(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)));
    for (int nr : nrs) {
        prog.push_back(bpf_jump_(BPF_JMP | BPF_JEQ | BPF_K, (unsigned int)nr, 0, 1));
        prog.push_back(bpf_stmt_(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    }
    prog.push_back(bpf_stmt_(BPF_RET | BPF_K, default_action));
    install_filter_(prog, what);
}

static ::std::vector<int> parse_syscalls_(const ::std::string& names) {
    ::std::vector<int> out;
    ::std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        auto it = syscall_table_().find(cur);
        if (it == syscall_table_().end())
            throw ::Yeet::Core::Exception("Sandbox: unknown syscall name '" + cur +
                            "' (not in the recognised set)");
        out.push_back(it->second);
        cur.clear();
    };
    for (char c : names) {
        if (c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r') flush();
        else cur.push_back(c);
    }
    flush();
    return out;
}

static void set_rlimit_(int resource, int64_t value, const char* what) {
    if (value < 0)
        sandbox_fail_(what, "the limit must be >= 0 (got " + ::std::to_string(value) + ")");
    struct rlimit rl;
    rl.rlim_cur = (rlim_t)value;
    rl.rlim_max = (rlim_t)value;
    if (setrlimit(resource, &rl) != 0)
        sandbox_fail_(what, ::std::string("setrlimit failed (") + ::std::strerror(errno) + ")");
}

// ── one action, on every thread ──────────────────────────────────────────────
// Three of the kernel interfaces used here act on the CALLING
// THREAD only: prctl(PR_SET_NO_NEW_PRIVS), capset(2) with the bounding/ambient prctls,
// and landlock_restrict_self(2). A Yeet program is never one thread by the time it
// hardens itself — the ControlBus worker pool and the reactor lanes are already running —
// so noNewPrivs, dropAllCapabilities and restrictFilesystem confined the thread that
// called them and left every other thread as it was: a closure running on a worker lane
// could still open any file after restrictFilesystem:, and still held every capability
// after dropAllCapabilities. (The seccomp calls were fixed for the same reason by an
// earlier audit, with the kernel's own TSYNC flag. These three have no such flag on the
// kernels this must run on, so the action is carried to each thread by a signal — the
// way glibc applies setuid() to all threads.)
//
// How: a handler for one real-time signal runs the action (raw syscalls only, so it is
// safe in a signal handler) and records its thread id and result. The caller signals each
// thread listed in /proc/self/task once, waits for all of them to answer, and scans again
// until a scan finds no thread it has not reached (a thread created meanwhile by one not
// yet reached would otherwise be missed; one created by a thread already reached inherits
// the restriction). Fail-closed: a thread that does not answer — it blocks the signal —
// or whose action fails makes the call raise.
namespace {
using thread_action_t = int (*)();          // returns 0, or an errno value
constexpr int kMaxThreads = 8192;
::std::atomic<thread_action_t> g_action{nullptr};
::std::atomic<int>  g_answered{0};
::std::atomic<int>  g_first_error{0};
::std::atomic<int>  g_answer_tid[kMaxThreads];
::std::mutex        g_all_threads_mutex;    // one such operation at a time

void all_threads_handler_(int) {
    int saved = errno;
    thread_action_t fn = g_action.load();
    int rc = fn ? fn() : 0;
    if (rc != 0) { int expected = 0; g_first_error.compare_exchange_strong(expected, rc); }
    int slot = g_answered.fetch_add(1);
    if (slot < kMaxThreads) g_answer_tid[slot].store((int)::syscall(SYS_gettid));
    errno = saved;
}

void run_on_every_thread_(thread_action_t fn, const char* what) {
    ::std::lock_guard<::std::mutex> lock(g_all_threads_mutex);
    const int sig = SIGRTMAX - 2;
    struct sigaction sa; ::std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = all_threads_handler_;
    sa.sa_flags = SA_RESTART;
    ::sigfillset(&sa.sa_mask);
    struct sigaction old;
    if (::sigaction(sig, &sa, &old) != 0)
        sandbox_fail_(what, ::std::string("could not install the signal handler that carries the change to every thread (") + ::std::strerror(errno) + ")");
    g_action.store(fn); g_answered.store(0); g_first_error.store(0);

    const pid_t pid = ::getpid();
    const int self = (int)::syscall(SYS_gettid);
    // The thread list is opened before anything is applied and kept open: once this
    // thread is confined (restrictFilesystem) it may no longer be able to open /proc.
    DIR* d = ::opendir("/proc/self/task");
    if (!d) {
        int e = errno; ::sigaction(sig, &old, nullptr); g_action.store(nullptr);
        sandbox_fail_(what, ::std::string("cannot list this process's threads (/proc/self/task: ") + ::std::strerror(e)
                            + "); if restrictFilesystem was called earlier, call this before it");
    }

    ::std::set<int> signalled;
    ::std::string failure;
    bool self_done = false;
    for (int round = 0; round < 64 && failure.empty(); ++round) {
        int fresh = 0;
        ::rewinddir(d);
        while (struct dirent* e = ::readdir(d)) {
            int tid = ::atoi(e->d_name);
            if (tid <= 0 || tid == self || signalled.count(tid)) continue;
            if (::syscall(SYS_tgkill, pid, tid, sig) == 0) { signalled.insert(tid); ++fresh; }
            else if (errno != ESRCH) { failure = ::std::string("could not signal a thread (") + ::std::strerror(errno) + ")"; break; }
        }
        if (!failure.empty()) break;
        // wait for every thread signalled so far that is still alive
        // (The wait is a yield loop against a monotonic deadline, not a sleep: the handlers
        // answer within microseconds, and these calls are not marked @blocking.)
        struct timespec t0; ::clock_gettime(CLOCK_MONOTONIC, &t0);
        for (long spins = 0; ; ++spins) {
            struct timespec now; ::clock_gettime(CLOCK_MONOTONIC, &now);
            const long waited_ms = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000;
            int answered = g_answered.load();
            if (answered >= (int)signalled.size()) break;
            // a signalled thread may have exited before running the handler: count the living
            if (spins % 4096 == 4095) {
                ::std::set<int> got; for (int k = 0; k < answered && k < kMaxThreads; ++k) got.insert(g_answer_tid[k].load());
                bool pending = false;
                for (int tid : signalled) {
                    if (got.count(tid)) continue;
                    if (::syscall(SYS_tgkill, pid, tid, 0) == 0) { pending = true; break; }   // alive and silent
                }
                if (!pending) break;
            }
            if (waited_ms >= 5000) { failure = "a thread did not take the change within 5 seconds (it has the signal blocked)"; break; }
            ::sched_yield();
        }
        if (!failure.empty()) break;
        if (fresh == 0) {
            if (self_done) break;                 // a whole scan after this thread's turn found nobody new: done
            // Every other thread has it. Now this thread — last, so that a failure above
            // leaves the caller able to report it — and then one more scan, for a thread
            // that one of the others started before its own turn came.
            int rc = fn();
            if (rc != 0) { failure = ::std::string("the kernel refused it (") + ::std::strerror(rc) + ")"; break; }
            self_done = true;
        }
    }
    ::closedir(d);
    if (failure.empty() && !self_done) failure = "threads kept appearing; the change could not be applied to all of them";
    int err = g_first_error.load();
    ::sigaction(sig, &old, nullptr);
    g_action.store(nullptr);
    if (!failure.empty()) sandbox_fail_(what, failure);
    if (err != 0) sandbox_fail_(what, ::std::string("a thread could not apply it (") + ::std::strerror(err) + ")");
}

// Read one "Name:\tvalue" field of every thread's status; true when all equal `want`.
bool every_thread_has_(const char* field, const ::std::string& want, ::std::string& offender) {
    DIR* d = ::opendir("/proc/self/task");
    if (!d) { offender = "cannot read /proc/self/task"; return false; }
    bool ok = true;
    while (struct dirent* e = ::readdir(d)) {
        if (::atoi(e->d_name) <= 0) continue;
        ::std::ifstream f(::std::string("/proc/self/task/") + e->d_name + "/status");
        if (!f.is_open()) continue;               // the thread has exited
        ::std::string line; bool seen = false;
        while (::std::getline(f, line)) {
            if (line.compare(0, ::std::strlen(field), field) != 0 || line.size() <= ::std::strlen(field) || line[::std::strlen(field)] != ':') continue;
            size_t p = line.find_first_not_of(" \t", ::std::strlen(field) + 1);
            ::std::string v = p == ::std::string::npos ? ::std::string() : line.substr(p);
            seen = true;
            if (v != want) { ok = false; offender = ::std::string("thread ") + e->d_name + " has " + field + " = " + v; }
            break;
        }
        (void)seen;
        if (!ok) break;
    }
    ::closedir(d);
    return ok;
}

int action_no_new_privs_() { return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 ? 0 : errno; }

int action_drop_caps_() {
    // S-2: the bounding and ambient sets first. Dropping a bounding capability needs
    // CAP_SETPCAP, so doing it AFTER capset had emptied the effective set — the order
    // this had — failed for every capability, silently, and the bounding set stayed full.
    // (Without CAP_SETPCAP the bounding set cannot be changed at all; that is not an
    // error: the permitted set is emptied below and no-new-privs keeps it empty.)
    ::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
    for (int cap = 0; cap <= 63; ++cap) ::prctl(PR_CAPBSET_DROP, cap, 0, 0, 0);
    struct __user_cap_header_struct hdr;
    hdr.version = _LINUX_CAPABILITY_VERSION_3;
    hdr.pid = 0;  // the calling thread
    struct __user_cap_data_struct data[2];
    ::std::memset(data, 0, sizeof(data));
    return ::syscall(SYS_capset, &hdr, data) == 0 ? 0 : errno;
}

::std::atomic<int> g_landlock_fd{-1};
int action_landlock_() {
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return errno;   // restrict_self needs it, per thread
    return ::syscall(__NR_landlock_restrict_self, g_landlock_fd.load(), 0) == 0 ? 0 : errno;
}
}  // namespace

// ── public API ───────────────────────────────────────────────────────────────

void Sandbox::noNewPrivs() {
    run_on_every_thread_(action_no_new_privs_, "noNewPrivs");   // S-1: every thread, not only this one
    ::std::string who;
    if (!every_thread_has_("NoNewPrivs", "1", who)) sandbox_fail_("noNewPrivs", who);
}

void Sandbox::limitOpenFiles(int64_t maxFds)       { set_rlimit_(RLIMIT_NOFILE, maxFds, "limitOpenFiles"); }
void Sandbox::limitMemoryBytes(int64_t maxBytes)   { set_rlimit_(RLIMIT_AS,     maxBytes, "limitMemoryBytes"); }
void Sandbox::limitCpuSeconds(int64_t maxSeconds)  { set_rlimit_(RLIMIT_CPU,    maxSeconds, "limitCpuSeconds"); }
void Sandbox::limitFileSizeBytes(int64_t maxBytes) { set_rlimit_(RLIMIT_FSIZE,  maxBytes, "limitFileSizeBytes"); }
void Sandbox::limitProcesses(int64_t maxProcs)     { set_rlimit_(RLIMIT_NPROC,  maxProcs, "limitProcesses"); }

void Sandbox::denySyscalls(const ::std::string& names) {
    ::std::vector<int> nrs = parse_syscalls_(names);
    if (nrs.empty()) throw ::Yeet::Core::Exception("Sandbox.denySyscalls: no syscall names given");
    install_seccomp_(nrs, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA), "denySyscalls");
}

void Sandbox::killSyscalls(const ::std::string& names) {
    ::std::vector<int> nrs = parse_syscalls_(names);
    if (nrs.empty()) throw ::Yeet::Core::Exception("Sandbox.killSyscalls: no syscall names given");
    install_seccomp_(nrs, SECCOMP_RET_KILL_PROCESS, "killSyscalls");
}

void Sandbox::allowSyscalls(const ::std::string& names) {
    ::std::vector<int> nrs = parse_syscalls_(names);
    if (nrs.empty()) throw ::Yeet::Core::Exception("Sandbox.allowSyscalls: no syscall names given");
    install_seccomp_allow_(nrs, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA), "allowSyscalls");
}

void Sandbox::dropAllCapabilities() {
    // S-1: on every thread. S-2: bounding and ambient sets before the effective set.
    run_on_every_thread_(action_drop_caps_, "dropAllCapabilities");
    ::std::string who;
    for (const char* field : { "CapEff", "CapPrm", "CapInh", "CapAmb" })
        if (!every_thread_has_(field, "0000000000000000", who)) sandbox_fail_("dropAllCapabilities", who);
}
// ── Landlock (filesystem confinement) ─────────────────────────────────────────
// Raw landlock(2) syscalls; strict fail-closed (P2-16, option a). Each call
// builds a ruleset, adds one PATH_BENEATH rule per listed path, and restricts the
// process to it. Rulesets stack, so repeated calls only ever narrow access.

static long ll_create_ruleset_(const ll_ruleset_attr* attr, size_t size, uint32_t flags) {
    return ::syscall(__NR_landlock_create_ruleset, attr, size, flags);
}
static long ll_add_rule_(int ruleset_fd, int rule_type, const void* attr, uint32_t flags) {
    return ::syscall(__NR_landlock_add_rule, ruleset_fd, rule_type, attr, flags);
}

// Map an r/w/x bitmask (R=1, W=2, X=4) to Landlock FS access rights. TRUNCATE is
// folded into write only when the running ABI (>= 3) supports it.
static uint64_t ll_fs_rights_(uint8_t rwx, int abi) {
    uint64_t a = 0;
    if (rwx & 1) a |= LL_FS_READ_FILE | LL_FS_READ_DIR;
    if (rwx & 2) a |= LL_FS_WRITE_FILE | LL_FS_REMOVE_DIR | LL_FS_REMOVE_FILE
                    | LL_FS_MAKE_CHAR | LL_FS_MAKE_DIR | LL_FS_MAKE_REG
                    | LL_FS_MAKE_SOCK | LL_FS_MAKE_FIFO | LL_FS_MAKE_BLOCK | LL_FS_MAKE_SYM;
    if ((rwx & 2) && abi >= 3) a |= LL_FS_TRUNCATE;
    if (rwx & 4) a |= LL_FS_EXECUTE;
    return a;
}

// Parse "path:modes, path:modes, ..." into (path, rwx-bitmask) pairs. Entries are
// comma-separated; within an entry the mode letters follow the LAST colon, so a
// path may itself contain a colon. r = read, w = write, x = execute.
static ::std::vector<::std::pair<::std::string, uint8_t>> parse_fs_spec_(const ::std::string& spec) {
    ::std::vector<::std::pair<::std::string, uint8_t>> out;
    auto trim = [](const ::std::string& s) -> ::std::string {
        size_t b = s.find_first_not_of(" \t\r\n");
        if (b == ::std::string::npos) return ::std::string();
        size_t e = s.find_last_not_of(" \t\r\n");
        return s.substr(b, e - b + 1);
    };
    size_t start = 0;
    while (start <= spec.size()) {
        size_t comma = spec.find(',', start);
        ::std::string entry = spec.substr(start, comma == ::std::string::npos ? ::std::string::npos : comma - start);
        start = (comma == ::std::string::npos) ? spec.size() + 1 : comma + 1;
        entry = trim(entry);
        if (entry.empty()) continue;
        size_t colon = entry.find_last_of(':');
        if (colon == ::std::string::npos)
            throw ::Yeet::Core::Exception("Sandbox.restrictFilesystem: entry '" + entry +
                            "' has no ':modes' (expected e.g. /var/app:rw)");
        ::std::string path = trim(entry.substr(0, colon));
        ::std::string acc  = trim(entry.substr(colon + 1));
        if (path.empty())
            throw ::Yeet::Core::Exception("Sandbox.restrictFilesystem: empty path in '" + entry + "'");
        if (acc.empty())
            throw ::Yeet::Core::Exception("Sandbox.restrictFilesystem: no mode letters for '" + path + "' (use r, w, x)");
        uint8_t rwx = 0;
        for (char c : acc) {
            if      (c == 'r') rwx |= 1;
            else if (c == 'w') rwx |= 2;
            else if (c == 'x') rwx |= 4;
            else throw ::Yeet::Core::Exception("Sandbox.restrictFilesystem: unknown mode letter '" +
                            ::std::string(1, c) + "' for '" + path + "' (use r, w, x)");
        }
        out.push_back({path, rwx});
    }
    return out;
}

void Sandbox::restrictFilesystem(const ::std::string& spec) {
    ::std::vector<::std::pair<::std::string, uint8_t>> rules = parse_fs_spec_(spec);
    if (rules.empty())
        throw ::Yeet::Core::Exception("Sandbox.restrictFilesystem: no path rules given");

    // Probe the supported Landlock ABI. A positive value is the version; -1 means
    // either no Landlock in the kernel (ENOSYS) or Landlock built in but not in the
    // active LSM list (EOPNOTSUPP). Strict fail-closed: without enforcement, stop.
    long abi = ll_create_ruleset_(nullptr, 0, LL_CREATE_RULESET_VERSION);
    if (abi < 1) {
        if (errno == ENOSYS)
            sandbox_fail_("restrictFilesystem", "this kernel has no Landlock support");
        if (errno == EOPNOTSUPP)
            sandbox_fail_("restrictFilesystem", "Landlock is disabled on this kernel (not in the active LSM list)");
        sandbox_fail_("restrictFilesystem", ::std::string("could not query the Landlock ABI (") + ::std::strerror(errno) + ")");
    }

    const uint64_t handled = ll_fs_rights_(1 | 2 | 4, (int)abi);
    ll_ruleset_attr rattr;
    rattr.handled_access_fs = handled;
    rattr.handled_access_net = 0;
    long rs = ll_create_ruleset_(&rattr, sizeof(rattr), 0);
    if (rs < 0)
        sandbox_fail_("restrictFilesystem", ::std::string("landlock_create_ruleset failed (") + ::std::strerror(errno) + ")");
    int ruleset_fd = (int)rs;

    for (const auto& pr : rules) {
        int pfd = ::open(pr.first.c_str(), O_PATH | O_CLOEXEC);
        if (pfd < 0) {
            int saved = errno; ::close(ruleset_fd);
            sandbox_fail_("restrictFilesystem", "cannot open path '" + pr.first + "' (" + ::std::strerror(saved) + ")");
        }
        ll_path_beneath_attr pb;
        pb.allowed_access = ll_fs_rights_(pr.second, (int)abi) & handled;
        pb.parent_fd = pfd;
        long ar = ll_add_rule_(ruleset_fd, LL_RULE_PATH_BENEATH, &pb, 0);
        int saved = errno; ::close(pfd);
        if (ar != 0) {
            ::close(ruleset_fd);
            sandbox_fail_("restrictFilesystem", "landlock_add_rule for '" + pr.first + "' failed (" + ::std::strerror(saved) + ")");
        }
    }

    // S-1: landlock_restrict_self confines the calling thread; every thread takes the same
    // ruleset here (each sets no-new-privs first, which restrict_self requires).
    g_landlock_fd.store(ruleset_fd);
    try { run_on_every_thread_(action_landlock_, "restrictFilesystem"); }
    catch (...) { g_landlock_fd.store(-1); ::close(ruleset_fd); throw; }
    g_landlock_fd.store(-1);
    ::close(ruleset_fd);
}

}  // namespace Yeet::System::Sandbox
