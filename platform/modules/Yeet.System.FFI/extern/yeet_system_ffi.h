// yeet_system_ffi.h — Yeet Standard Library: Yeet.System.FFI
// Yeet usage: import Yeet.System.FFI: <names>;
// Part of the Yeet stdlib: module Yeet.System.FFI. Compiles on its own after yeet_core.h.
//
// FFI-2: the connective tissue between stdlib objects and native bindings.
//
// Provides `Pointer` — an opaque, value-typed wrapper around a raw `void*`.
// Native binding shims (e.g. an out-of-tree extern module wrapping a C library)
// can accept and return a `Pointer` so a native handle can be carried through
// Yeet code without Yeet ever dereferencing it. Yeet treats a Pointer as an
// opaque token it can create (null / fromAddress:), test (isNull), inspect
// (address), and compare (equals:). It deliberately exposes no dereference —
// reading or writing through the address is the native side's job.
//
// Raw socket/file descriptors are exposed separately as plain `Int`
// (see Socket.rawFd / UDPSocket.rawFd in the Sockets module); a descriptor is an
// integer, not a pointer, so it does not need this type.
//
// HEADER-ONLY BY DESIGN. Every definition below is `inline`. The monolithic
// build includes this header (manifest-driven) but does NOT compile
// yeet_system_ffi.cpp — that .cpp exists only to give the SDK's CMake a
// translation unit to archive. Do NOT move any definition out of this header
// into the .cpp: out-of-line symbols would fail to link in the monolithic
// build, which never compiles the .cpp.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include <cstdint>

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only). YEET_PROP on a zero-arg
// method surfaces it as a dot-access property as well as a selector. Defined after the
// includes (the convention for a module that includes another marked one, R3).
#if defined(YEET_GENERATING)
  #define YEET_API   [[clang::annotate("yeet:api")]]
  #define YEET_PROP  [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_PROP
#endif

namespace Yeet::System::FFI {

// ---- Module: FFI ----

// Opaque pointer handle. A value type: copying a Pointer copies the address,
// not the pointee. Yeet cannot dereference it — it is purely a carrier for
// native code that produced or will consume the address.
class Pointer {
public:
    void* _raw = nullptr;

    Pointer() = default;
    explicit Pointer(void* p) : _raw(p) {}

    /// True when the wrapped address is null.
    /// @query
    YEET_API inline bool isNull() const { return _raw == nullptr; }

    /// The wrapped address as an Int, for inspection or for round-tripping a pointer value through integer-only boundaries.
    /// @query
    YEET_API inline int64_t address() const {
        return static_cast<int64_t>(reinterpret_cast<uintptr_t>(_raw));
    }

    /// Pointer identity: true when both wrap the same address, not a comparison of the pointees.
    YEET_API inline bool equals(const Pointer& other) const { return _raw == other._raw; }

    /// The null (zero-address) Pointer constant.
    YEET_API static inline Pointer zero() { return Pointer(); }

    /// A Pointer reconstructed from an integer address.
    YEET_API static inline Pointer fromAddress(int64_t addr) {
        return Pointer(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)));
    }
};

}  // namespace Yeet::System::FFI

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_PROP
