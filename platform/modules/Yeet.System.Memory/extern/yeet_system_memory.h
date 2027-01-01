// yeet_system_memory.h — Yeet Standard Library: memory-mapped files & shared memory (MEM-1)
// Yeet usage: import Yeet.System.Memory: <names>;
//
// `MemoryMap` wraps mmap(2): map a file for demand-paged access without reading
// the whole thing into a Bytes buffer, or create an anonymous shared region
// (backed by a memfd) for zero-copy IPC between cooperating processes.
//
// The shared-memory path pairs with fd passing (OS UnixSocket sendFd:/receiveFd,
// NET-3): process A does [MemoryMap createShared:N], passes .rawFd over a Unix
// socket, and process B does [MemoryMap fromFd:fd size:N] — both then touch the
// same physical pages.
//
// NOTE: this is NOT executable memory / JIT (no PROT_EXEC); Yeet is transpiled
// ahead of time and has no use for it. Access is bounds-checked: out-of-range
// offsets throw rather than corrupting memory.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only).
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). Every MemoryMap factory throws a Core
// Exception naming the path/size/fd and the OS reason on failure, so all four are NonNull.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

#include "yeet_core.h"
#include <cstdint>
#include <cstddef>
#include <string>
#include <memory>

namespace Yeet::System::Memory {

/// @lane handle
class MemoryMap : public ::Yeet::Core::rt::Homed {
public:
    void*  _addr     = nullptr;   // mapping base (nullptr when invalid/closed)
    int    _fd       = -1;        // backing fd (file fd, or memfd for shared)
    size_t _size     = 0;
    bool   _writable = false;
    bool   _ownsFd   = false;     // close _fd on close()? (not for fromFd:)

    // ---- factories (throw on failure; never null) ----
    /// Read-only, demand-paged view of an existing file. Throws (a Core Exception with the path and OS reason) if the file cannot be opened, is empty, or cannot be mapped; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<MemoryMap> mapFile(const ::std::string& path);
    /// Read-write view of an existing file; writes reach disk on sync. Throws if the file cannot be opened, is empty, or cannot be mapped; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<MemoryMap> mapFileWritable(const ::std::string& path);
    /// Create an anonymous, zero-filled shared-memory region of the given size for zero-copy IPC. Throws for a non-positive size or if the region cannot be created or mapped; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<MemoryMap> createShared(int64_t size);
    /// Map an already-open fd (e.g. one received over a Unix socket) as a shared read-write region; does not take ownership of the fd. Throws for an invalid fd, a non-positive size, or a mapping failure; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<MemoryMap> fromFd(int64_t fd, int64_t size);

    // ---- access (all bounds-checked) ----
    /// The number of bytes in the mapping.
    YEET_API int64_t count() const { return (int64_t)_size; }
    int64_t get_length() const { return (int64_t)_size; }   // L2: not Yeet surface — the size is `count`
    /// Whether the mapping is currently valid (not closed).
    YEET_API bool    get_isValid() const { return _addr != nullptr; }
    /// Whether the object behind the mapping is sealed against shrinking. True for createShared: regions (and for fromFd: on one); false for files. When false, another process that truncates the file or region makes the next access here a fatal bus error.
    YEET_API bool    get_isShrinkProof() const;
    /// The backing file descriptor — e.g. to pass over a Unix socket for shared-memory IPC.
    YEET_API int64_t rawFd() const { return _fd; }

    /// Read the byte at an offset (bounds-checked).
    YEET_API int64_t byteAt(int64_t offset) const {
        if (!_addr) throw ::Yeet::Core::Exception("MemoryMap: read from a closed mapping");
        if (offset < 0 || (size_t)offset >= _size)
            throw ::Yeet::Core::IndexOutOfBoundsException(offset, (int64_t)_size);
        return (int64_t)((const unsigned char*)_addr)[offset];
    }
    /// Write a byte at an offset (bounds-checked). Throws if the value is outside 0..255.
    YEET_API_AS("setByte:at:") void setByteAt(int64_t value, int64_t offset) {
        if (!_addr) throw ::Yeet::Core::Exception("MemoryMap: write to a closed mapping");
        if (!_writable) throw ::Yeet::Core::Exception("MemoryMap.setByte: mapping is read-only");
        if (offset < 0 || (size_t)offset >= _size)
            throw ::Yeet::Core::IndexOutOfBoundsException(offset, (int64_t)_size);
        // the value was masked (setByte:300 stored 44). Bytes setByte:at:
        // raises for a value outside 0..255 ("mask explicitly if wrapping is wanted"); same rule.
        if (value < 0 || value > 255)
            throw ::Yeet::Core::Exception("MemoryMap.setByte: value " + ::std::to_string(value) + " out of range 0..255");
        ((unsigned char*)_addr)[offset] = (unsigned char)value;
    }
    /// Read a range of the mapping as a Bytes value (bounds-checked).
    YEET_API ::Yeet::Core::Bytes   readRange(int64_t offset, int64_t length) const;
    /// Write a Bytes value into the mapping at an offset (bounds-checked).
    YEET_API_AS("writeBytes:at:") void writeBytes(const ::Yeet::Core::Bytes& b, int64_t offset);

    /// Flush a writable, file-backed mapping to disk. Throws if the write-back fails.
    YEET_API void sync();
    /// Unmap the region (and close the fd if owned); idempotent.
    YEET_API void close();

    ~MemoryMap() { close(); }
};
using MemoryMapPtr = ::std::shared_ptr<MemoryMap>;

}  // namespace Yeet::System::Memory

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
