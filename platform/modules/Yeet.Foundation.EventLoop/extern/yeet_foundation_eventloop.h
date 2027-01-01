// yeet_foundation_eventloop.h — Yeet Standard Library: Yeet.Foundation.EventLoop
// Yeet usage: import Yeet.Foundation.EventLoop: <names>;  (engine; app code rarely names it directly)
// Part of the Yeet stdlib: module Yeet.Foundation.EventLoop. Compiles on its own after yeet_core.h.
//
// EventLoop is the single readiness-demultiplexing loop (epoll). It is
// foundational: sockets, files, timerfds and the wake eventfd are all just
// fds to it. Concurrency, not parallelism — one loop, no worker pool.
// Lifetime is liveness-based: runUntilEmpty() returns once no ref'd handle
// remains, which is how the generated main() decides when to exit.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

// Yeet API breadcrumb macro — inline so the header is self-contained; a no-op in a
// normal build, a [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only).
#if defined(YEET_GENERATING)
  #define YEET_API  [[clang::annotate("yeet:api")]]
#else
  #define YEET_API
#endif

#include "yeet_core.h"

// System + std includes BEFORE the namespace, so these symbols land in the
// global namespace (includes precede the module's namespace).
#include <functional>
#include <unordered_map>
#include <vector>
#include <mutex>
#include <atomic>
#include <thread>
#include <cstdint>
#include <cstring>
#include <cerrno>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace Yeet::Foundation::EventLoop {

// Readiness interest flags. Bit values, OR-able. Kept abstract so callers
// never see EPOLLIN/EPOLLOUT — keeps the epoll choice swappable later.
//
// Hangup. The kernel sets EPOLLERR/EPOLLHUP on a reset or errored fd
// whether or not they were asked for, and level-triggered epoll reports them on
// every pass until the fd is acted on. from_epoll used to drop both, so a handler
// registered for Write only (a socket waiting to send) was called with ready == 0
// forever — a 100 % CPU spin with no onClose:. A peer that merely closes (FIN)
// reports only EPOLLRDHUP, and only if asked: requesting Hangup asks for it.
// A handler that does not look at Hangup behaves exactly as before; one that does
// (Socket) closes and unregisters, and the loop goes back to sleep.
enum class IoInterest : uint32_t {
    Read   = 0x1,
    Write  = 0x2,
    Hangup = 0x4,   // reported for EPOLLERR | EPOLLHUP always, and for EPOLLRDHUP (peer closed) when requested
};

class EventLoopException : public ::Yeet::Core::Exception {
public:
    explicit EventLoopException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

class EventLoop {
public:
    // events arg is the abstract IoInterest bitmask that became ready.
    using Handler = ::std::function<void(uint32_t)>;

    // C1.2: with more than one lane, shared() is lane 0's loop (the main lane's) — the
    // back-compatible way to name lane 0's reactor. The harvested /// below is kept as the
    // original one-liner on purpose, so C1.2 changes no Yeet surface and no manifest entry.
    /// The process-wide singleton event loop.
    YEET_API static EventLoop& shared();

    // The event loop of the CALLING thread's lane: a worker reactor thread's own loop,
    // else lane 0's loop (shared()). Internal C++ plumbing — deliberately NOT a YEET_API
    // mark, so it is not part of the Yeet surface or the manifest (C1 changes no surface).
    // The Foundation reactor host (C1.2) binds a worker thread to its loop when the lane
    // starts; the main thread never binds, so current() there is shared(). At one lane
    // every thread resolves to shared(), so a site reading current() in place of shared()
    // is byte-identical then (R4).
    static EventLoop& current();

    // Bind the CALLING thread to this loop as its lane's reactor (the reactor host calls
    // this on a worker lane's thread at startup; one loop per thread, for its life).
    // unbind restores the shared()/lane-0 fallback at teardown. Internal, unmarked.
    void bind_current_thread();
    static void unbind_current_thread();

    // Create a fresh, process-lifetime worker reactor loop (ReactorPool, C1.2). Opens the
    // private ctor through a named factory so worker-loop creation stays explicit and
    // greppable while shared() remains the only singleton entry. The loop is never
    // destroyed (R8: a timer/socket may removeFd on it at a late teardown); the pool roots
    // it, so it stays reachable at exit (LSan-clean). Internal, unmarked.
    static EventLoop* create_worker();

    // Register / update / remove an fd. `interest` is an IoInterest bitmask.
    // `ref=false` marks the handle "don't keep the process alive on my
    // account" (libuv unref) — it is still serviced, but does not count
    // toward runUntilEmpty()'s liveness.
    void addFd(int fd, uint32_t interest, Handler cb, bool ref = true);
    void modifyFd(int fd, uint32_t interest);
    void removeFd(int fd);

    // Drive methods — the loop runs on whichever thread calls these.
    /// Run a single wait-and-dispatch pass and return how many fds were serviced.
    YEET_API int  runOnce(int64_t timeoutMs);
    /// Run the loop until stop() is called.
    YEET_API void run();
    /// Run until no ref'd handle remains (or stop() is called) — how the generated main() decides to exit.
    YEET_API void runUntilEmpty();
    /// Signal the loop to stop and wake it.
    YEET_API void stop();

    // Post a closure to run on the loop thread on its next pass, then wake the loop.
    // Safe to call from any thread. This is the "post onto the loop thread" entry
    // (L1.2) the main-lane mailbox rides so a cross-thread publish is delivered on
    // the main thread. A posted closure is one-shot work: it does NOT count toward
    // runUntilEmpty()'s liveness (only ref'd fd handles do).
    void postToLoop(::std::function<void()> fn);

    size_t liveHandleCount();      // handles counting toward liveness

    // A ref'd handle may NAME itself so a stuck exit
    // is attributable: `describe` is called when someone asks what is keeping the process
    // alive (liveHandleDescriptions). Optional, unmarked plumbing; a handle without one reads
    // as "fd <n>". Setting it on an unregistered fd is a no-op.
    void describeFd(int fd, ::std::function<::std::string()> describe);
    // One line per ref'd handle, from its describer (or "fd <n>"), in no particular order —
    // what `runUntilEmpty` is waiting on right now.
    ::std::vector<::std::string> liveHandleDescriptions();

    ~EventLoop();

private:
    EventLoop();
    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    void wake();        // interrupt epoll_wait from any thread
    void drainWake();

    // Per-thread lane->loop binding (mirrors Lane::_slot()): the loop the calling
    // thread's reactor drives, or nullptr when unbound (the main thread / one lane),
    // where current() falls back to shared(). thread_local function-local static, so
    // one slot per thread and ODR-safe; defined in the .cpp (single TU).
    static EventLoop*& _slot();

    // `gen` identifies THIS registration of the descriptor number.
    // epoll hands back whatever tag the registration carried, and a pass collects up to 64
    // events before dispatching any. If an earlier handler in the pass closes descriptor 7
    // and a new connection is given number 7 and registered, the event already collected
    // for the OLD 7 used to be delivered to the NEW 7's handler — readable, or "your peer
    // has hung up", on a connection nothing had happened to. The tag is (gen, fd); an
    // event whose gen is not the current registration's is for a descriptor that is gone.
    struct Reg { uint32_t interest; Handler cb; bool ref; ::std::function<::std::string()> describe; uint32_t gen = 0; };
    uint32_t _nextGen = 1;                       // under _mtx; 0 is the wake fd's

    int _epfd   = -1;
    int _wakefd = -1;
    ::std::atomic<bool>   _stop{false};
    ::std::atomic<bool>   _dispatching{false};   // true while inside runOnce(). Atomic so a single
                                                 // compare-exchange on entry rejects BOTH reentrant
                                                 // pumping (HTTP runUntilDone/poll from a handler)
                                                 // and a second thread pumping concurrently (L0.6):
                                                 // the loop is single-pump by contract.
    ::std::mutex          _mtx;     // guards _regs
    ::std::unordered_map<int, Reg> _regs;
    ::std::atomic<size_t> _refCount{0};
    ::std::mutex          _post_mtx;             // guards _posted
    ::std::vector<::std::function<void()>> _posted;  // closures to run on the loop thread (postToLoop)
};

// ── ReactorPool — the Foundation reactor host (C1.2) ─────────────────────────────────
// Owns the worker lanes' threads and EventLoops. Internal runtime (no Yeet surface, no
// YEET_API mark, nothing harvested into the manifest). It pairs each Core Lane (minted
// from LaneRegistry) with an EventLoop on its own thread; one turn of a worker is
// runOnce() then that lane's mailbox drain — both on the lane's thread, in order.
//
// Lane 0 is NOT owned here: it is the main thread, driven by the app / window / headless
// pump as before. The pool creates only the YEET_LANES *worker* lanes beside lane 0.
// start() at a worker count of 0 (YEET_LANES unset/empty/0) spawns nothing, so a program
// at the dark default is byte-identical to pre-C1.2 (R4).
//
// YEET_LANES=auto is a supported opt-in value — it resolves to the
// machine's core count (reactor_auto_count(), matching the ControlBus offload pool). The
// DEFAULT stays dark: we weighed flipping it to auto but it runs the single-lane unit-test
// corpus multi-lane, so auto is opt-in and unset is unchanged (R4 holds).
//
// Lifetime (decided, R8): worker EventLoops are PROCESS-LIFETIME. stop() joins the worker
// threads but never destroys the loop objects, so a late timer/socket teardown
// (_loop->removeFd) always hits a live loop — exactly as lane 0's shared() does today.
// The pool is an immortal singleton that roots the loops (and the Core worker lanes stay
// in the registry), so the loops are reachable at exit; their fds are reclaimed by the OS.
class ReactorPool {
public:
    static ReactorPool& instance();

    // Create and start the worker lanes from YEET_LANES. Idempotent: a no-op while already
    // running, and (after stop()) it REUSES the lanes/loops it already minted rather than
    // minting more. Call once at startup, single-threaded, before worker work begins.
    void start();

    // Signal stop, wake each worker loop, and join the worker threads (each drains its
    // mailbox a final time). The loop objects and Core lanes persist (process-lifetime);
    // only the std::thread handles are released. Idempotent.
    void stop();

    // The number of worker threads currently running (0 at the dark default).
    ::std::size_t count() const;

    // The i-th worker lane (0..configured_worker_count()-1). Valid after start() has minted
    // them; stable for the life of the process. For tests and connection sharding (C1.4).
    ::Yeet::Core::rt::Lane& worker_lane(::std::size_t i);

    // The configured worker-lane count from YEET_LANES: unset / empty / "0" / non-numeric -> 0
    // (dark, R4); "auto" -> AUTO (reactor_auto_count,  opt-in); a positive integer N
    // -> N worker lanes beside lane 0.
    static ::std::size_t configured_worker_count();

    // The auto worker count (YEET_LANES=auto): the machine's core count, or a sensible 2 when
    // unknown (as the ControlBus offload pool).
    static ::std::size_t reactor_auto_count();

private:
    ReactorPool() = default;
    ReactorPool(const ReactorPool&) = delete;
    ReactorPool& operator=(const ReactorPool&) = delete;

    struct Worker {
        ::std::thread        thread;
        ::std::atomic<bool>  stop{false};
        ::std::atomic<bool>  exited{false};   // set as the worker leaves its loop (stop() pumps the caller's lane until then)
    };

    void _run_worker(Worker* w, ::Yeet::Core::rt::Lane* lane, EventLoop* loop);

    ::std::vector<::Yeet::Core::rt::Lane*>      _lanes;   // worker lanes (process-lifetime, reused on restart)
    ::std::vector<EventLoop*>                   _loops;   // worker loops (process-lifetime, never freed)
    ::std::vector<::std::unique_ptr<Worker>>    _workers; // live thread handles (released on stop)
    mutable ::std::mutex                        _m;
    bool                                        _running = false;
};

}  // namespace Yeet::Foundation::EventLoop

#undef YEET_API   // module-local scaffolding; leave no unprefixed macro behind (R3)
