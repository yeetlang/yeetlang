// yeet_system_sandbox.h — Yeet Standard Library: Yeet.System.Sandbox
// Yeet usage: import Yeet.System.Sandbox: <names>;
// Part of the Yeet stdlib: module Yeet.System.Sandbox. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

// Yeet API breadcrumb macro — defined inline so this header is self-contained.
// No-op in a normal build; the generator compiles with -DYEET_GENERATING to turn
// it into a [[clang::annotate]] it reads from the Clang AST. The /// line above a
// marked member is harvested as its documentation (behaviour only).
#if defined(YEET_GENERATING)
  #define YEET_API  [[clang::annotate("yeet:api")]]
#else
  #define YEET_API
#endif

#include "yeet_core.h"   // Exception

namespace Yeet::System::Sandbox {

// ---- Module: Sandbox ----
//
// RT-5 — process self-hardening. Every call here REDUCES this process's
// privileges and is ONE-WAY: there is no undo. Apply them late in start-up —
// after you've opened the files/sockets you need and before you touch untrusted
// input — so a bug in a parser or a compromised dependency can't escalate into
// arbitrary file, network, or process access.
//
// Mechanisms, all via raw kernel interfaces (no libseccomp / libcap dependency):
//   noNewPrivs            prctl(PR_SET_NO_NEW_PRIVS)
//   limit*                setrlimit(2) (soft and hard set together)
//   denySyscalls/kill*    seccomp-BPF filter (implies no-new-privs)
//   dropAllCapabilities   capset(2) + bounding/ambient set drop
//   restrictFilesystem    landlock(2) — confine file access to named path trees
//
// Every call applies to the WHOLE PROCESS. seccomp filters use the kernel's TSYNC; the
// three interfaces that are per-thread in the kernel (no-new-privs, capabilities,
// Landlock) are carried to each existing thread.
//
// Linux/x86-64 only (the seccomp filter pins AUDIT_ARCH_X86_64). P2-16: every call
// here is fail-closed — if the kernel rejects the request, a worker thread cannot be
// synchronised, or a syscall name is unrecognised, the call RAISES rather than
// returning a status a caller might ignore. A security primitive must not quietly do
// nothing: a caller that reaches the next line knows the hardening (or the sandbox)
// actually took. Wrap a call in try/catch only where a failure to harden is genuinely
// non-fatal.
//
// SCOPE — denylist vs allowlist (ADV-§4). denySyscalls/killSyscalls are a
// *denylist*: a named syscall is blocked and everything else is allowed. That is
// sound for reducing *this* process's own attack surface (drop exec, ptrace, the
// mount family, …), but it is NOT a boundary for running untrusted code. A
// denylist is only as complete as its list: syscalls have aliases (open/openat/
// openat2) and the kernel gains new ones every release, so anything you did not
// name — including calls that did not exist when the list was written — is
// permitted. Containing hostile code needs the opposite default: allowSyscalls
// (below) is that allowlist — ONLY the named syscalls run and every other call,
// present or future, is refused. Use allowSyscalls, not denySyscalls/killSyscalls,
// to sandbox plugins or user-supplied code. (All three also refuse the entire x32
// ABI, so a denied call cannot be re-entered under its x32 number.)
//
// limitMemoryBytes caps RLIMIT_AS (virtual address space), which is a poor fit
// for this runtime: lanes (threads) reserve large stacks and the allocator/GC
// reserve virtual arenas, so a limit meant to bound real (resident) memory is
// either hit spuriously — a later [Lane spawn] fails because the mapping would
// exceed RLIMIT_AS, nondeterministically — or set so high it bounds nothing.
// Prefer bounding real memory out of process (a cgroup v2 memory.max, or the
// container/unit limit) and treat limitMemoryBytes as a coarse backstop, not a
// precise cap.
class Sandbox {
public:
    /// Permanently block privilege gain through setuid/setcap executables, on every thread of the process (existing worker threads included); also the precondition for installing a syscall filter unprivileged. One-way, and cheap to call unconditionally at start-up. Raises if the kernel refused it (the hardening was NOT applied).
    YEET_API static void noNewPrivs();

    /// Cap how many file descriptors the process may keep open; the soft and hard limits are set together, so it can never be raised again. Raises if the kernel refused it.
    YEET_API static void limitOpenFiles(int64_t maxFds);       // RLIMIT_NOFILE
    /// Cap the process's address space (virtual memory), soft and hard together; irreversible. Raises if the kernel refused it.
    YEET_API static void limitMemoryBytes(int64_t maxBytes);   // RLIMIT_AS  (address space)
    /// Cap total CPU time; the kernel signals the process at the soft limit and kills it at the hard limit. Irreversible. Raises if the kernel refused it.
    YEET_API static void limitCpuSeconds(int64_t maxSeconds);  // RLIMIT_CPU
    /// Cap the size of any single file the process can write; irreversible. Raises if the kernel refused it.
    YEET_API static void limitFileSizeBytes(int64_t maxBytes); // RLIMIT_FSIZE
    /// Cap how many processes the user may create — a fork-bomb guard; irreversible. Raises if the kernel refused it.
    YEET_API static void limitProcesses(int64_t maxProcs);     // RLIMIT_NPROC

    /// Install a seccomp filter that makes the named syscalls fail with EPERM while allowing everything else, on every thread of the process (existing worker threads included); implies no-new-privs and is irreversible. Raises if the kernel refused it, a thread could not be synchronised, or a name is not a recognised syscall — so a failure to sandbox is never silent.
    YEET_API static void denySyscalls(const ::std::string& names);
    /// Install a seccomp filter that kills the process the instant any of its threads attempts any of the named syscalls; implies no-new-privs and is irreversible. Raises if the kernel refused it, a thread could not be synchronised, or a name is not a recognised syscall.
    YEET_API static void killSyscalls(const ::std::string& names);
    /// Install a default-DENY seccomp filter: ONLY the named syscalls are allowed; every other syscall (including ones added in a future kernel) fails with EPERM, on every thread of the process. This is the allowlist model — the one that can contain code you do not trust, unlike denySyscalls/killSyscalls which only harden. There is no hidden baseline: you must name every syscall the process will make after this call, the Yeet runtime's own included (memory, futex, time, exit, I/O on already-open fds, …); capture that set with strace on the real workload. Implies no-new-privs and is irreversible. Raises if the kernel refused it, a thread could not be synchronised, or a name is not a recognised syscall — so you can never run on past a sandbox that did not take.
    YEET_API static void allowSyscalls(const ::std::string& names);

    /// Drop every Linux capability on every thread of the process, including the ambient set and (when the process may change it) the bounding set, so even a process that started privileged loses all capability-gated powers. Irreversible; a no-op if none are held. Raises if the kernel refused the drop.
    YEET_API static void dropAllCapabilities();

    /// Confine the filesystem access of every thread of this process (existing worker threads included) to the named path trees (Linux Landlock). Call it last: once confined, the process may be unable to read /proc, which noNewPrivs and dropAllCapabilities need. Paths, each with an access mode: r = read files and list directories, w = create/write/delete/rename-within, x = execute. Access is granted on each path and everything beneath it; everything outside the listed trees becomes inaccessible. Only FUTURE opens are affected, so open the files and sockets you need FIRST, then call this. Repeatable: each call further restricts (access can only shrink), and it is irreversible. Strict fail-closed: if the kernel has no Landlock or it is disabled at boot, or any listed path cannot be opened, the call RAISES rather than leaving the process unconfined — a caller that reaches the next line knows the confinement took. On a kernel below Landlock ABI 3, in-place truncation via ftruncate of an already-reachable file is not separately restricted; the path open rules still apply. Spec grammar: comma-separated "path:modes", e.g. "/etc:r, /var/app:rw, /usr/bin:rx".
    YEET_API static void restrictFilesystem(const ::std::string& spec);
};

}  // namespace Yeet::System::Sandbox

// Module-local scaffolding; undefine so the header leaves no unprefixed macro (contract R3).
#undef YEET_API
