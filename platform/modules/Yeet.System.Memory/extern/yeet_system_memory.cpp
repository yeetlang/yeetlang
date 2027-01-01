// yeet_system_memory.cpp — mmap(2)-backed MemoryMap.
//
// System headers are included at GLOBAL scope, before the module header pulls in
// core.h: core.h includes several system headers *inside* a Yeet namespace, which
// would otherwise drag mmap/MAP_*/memfd into it as incomplete types. Pulling
// the real definitions in first (guards then suppress the in-namespace re-include)
// keeps ::mmap, MAP_SHARED, etc. at global scope. Same approach as the NET-3
// SCM_RIGHTS helpers.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <linux/memfd.h>   // MFD_CLOEXEC, MFD_ALLOW_SEALING (older glibc headers lack them)
#include <unistd.h>
#include <cstring>
#include <cerrno>

#include "yeet_system_memory.h"

namespace Yeet::System::Memory {

namespace {
::std::shared_ptr<MemoryMap> make_map(void* addr, int fd, size_t size, bool writable, bool ownsFd) {
    auto m = ::std::make_shared<MemoryMap>();
    m->_addr = addr; m->_fd = fd; m->_size = size;
    m->_writable = writable; m->_ownsFd = ownsFd;
    return m;
}
}  // namespace

// Null-safety follow-up 5: the factories throw a ::Yeet::Core::Exception naming the path
// (or size/fd) and the OS reason, and return NonNull<MemoryMap>; a failure is never a nil.
namespace {
[[noreturn]] void map_fail_(int fd, const ::std::string& msg) {
    int e = errno;
    if (fd >= 0) ::close(fd);
    throw ::Yeet::Core::Exception(msg + ": " + ::std::strerror(e));
}
}  // namespace

// how both file factories open their file.
//   R-1  a NUL in the path: open() stops reading at it, so "<dir>/real\0.secret" mapped
//        "<dir>/real" — a different file from the one the String names. Refused.
//   R-2  a named pipe: open(O_RDONLY) waits for a writer, for ever. Opened non-blocking, and
//        anything that is not a regular file is refused by name (a pipe, a directory and a
//        device were refused before only by accident: "is empty", or mmap's "No such device").
//   R-4  O_CLOEXEC, as everywhere else in the runtime.
namespace {
int open_regular_(const ::std::string& path, int flags, const char* who, struct stat& st) {
    if (path.find('\0') != ::std::string::npos)
        throw ::Yeet::Core::Exception(::std::string(who) + ": the path contains a NUL byte");
    int fd = ::open(path.c_str(), flags | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) map_fail_(-1, ::std::string(who) + ": cannot open " + path + ((flags & O_ACCMODE) == O_RDWR ? " read-write" : ""));
    if (::fstat(fd, &st) != 0) map_fail_(fd, ::std::string(who) + ": cannot stat " + path);
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        throw ::Yeet::Core::Exception(::std::string(who) + ": " + path + " is not a regular file");
    }
    return fd;
}
}  // namespace

::Yeet::Core::NonNull<MemoryMap> MemoryMap::mapFile(const ::std::string& path) {
    struct stat st;
    int fd = open_regular_(path, O_RDONLY, "MemoryMap.mapFile", st);
    if (st.st_size <= 0) { ::close(fd); throw ::Yeet::Core::Exception("MemoryMap.mapFile: " + path + " is empty (nothing to map)"); }
    size_t size = (size_t)st.st_size;
    void* addr = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (addr == MAP_FAILED) map_fail_(fd, "MemoryMap.mapFile: mmap of " + path + " failed");
    return make_map(addr, fd, size, false, true);
}

::Yeet::Core::NonNull<MemoryMap> MemoryMap::mapFileWritable(const ::std::string& path) {
    struct stat st;
    int fd = open_regular_(path, O_RDWR, "MemoryMap.mapFileWritable", st);
    if (st.st_size <= 0) { ::close(fd); throw ::Yeet::Core::Exception("MemoryMap.mapFileWritable: " + path + " is empty (nothing to map)"); }
    size_t size = (size_t)st.st_size;
    void* addr = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) map_fail_(fd, "MemoryMap.mapFileWritable: mmap of " + path + " failed");
    return make_map(addr, fd, size, true, true);
}

::Yeet::Core::NonNull<MemoryMap> MemoryMap::createShared(int64_t size) {
    if (size <= 0) throw ::Yeet::Core::Exception("MemoryMap.createShared: size must be positive (got " + ::std::to_string(size) + ")");
    // the region is made for handing its fd to another process, and
    // whoever holds the fd could ftruncate it to nothing — after which the next byteAt: here
    // is a SIGBUS, which nothing can catch. The region is sealed against shrinking once it
    // has its size (it can still be written, and grown). R-4: close-on-exec.
    int fd = (int)::syscall(SYS_memfd_create, "yeet_shm", (unsigned)(MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (fd < 0) map_fail_(-1, "MemoryMap.createShared: memfd_create failed");
    if (::ftruncate(fd, (off_t)size) != 0) map_fail_(fd, "MemoryMap.createShared: ftruncate to " + ::std::to_string(size) + " bytes failed");
    if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != 0) map_fail_(fd, "MemoryMap.createShared: cannot seal the region against shrinking");
    void* addr = ::mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) map_fail_(fd, "MemoryMap.createShared: mmap of " + ::std::to_string(size) + " bytes failed");
    return make_map(addr, fd, (size_t)size, true, true);
}

::Yeet::Core::NonNull<MemoryMap> MemoryMap::fromFd(int64_t fd, int64_t size) {
    if (fd < 0) throw ::Yeet::Core::Exception("MemoryMap.fromFd: invalid fd " + ::std::to_string(fd));
    if (size <= 0) throw ::Yeet::Core::Exception("MemoryMap.fromFd: size must be positive (got " + ::std::to_string(size) + ")");
    // the caller's size was trusted. A mapping longer than the object
    // behind the fd passes byteAt:'s bounds check and then faults with SIGBUS (not
    // catchable) on the first page past the real end. Ask the kernel for the real
    // length and refuse a size beyond it; a size that cannot be known (a device,
    // a shared-memory object reporting 0) is left to the caller as before.
    {
        struct stat st;
        if (::fstat((int)fd, &st) == 0 && (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) && st.st_size >= 0
                && size > (int64_t)st.st_size)
            throw ::Yeet::Core::Exception("MemoryMap.fromFd: size " + ::std::to_string(size)
                + " exceeds the object behind fd " + ::std::to_string(fd) + " (" + ::std::to_string((long long)st.st_size)
                + " bytes) — a mapping past the end would fault with SIGBUS on access");
    }
    // the other side still holds this fd and could shrink the object
    // under the mapping (SIGBUS on the next access here). If the object accepts seals — a
    // region from createShared always does, and already has this one — seal it against
    // shrinking. An object that cannot be sealed (a regular file; a memfd made without
    // sealing) is mapped as before: get_isShrinkProof says which it is.
    (void)::fcntl((int)fd, F_ADD_SEALS, F_SEAL_SHRINK);
    void* addr = ::mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, (int)fd, 0);
    if (addr == MAP_FAILED) throw ::Yeet::Core::Exception("MemoryMap.fromFd: mmap of fd " + ::std::to_string(fd) + " (" + ::std::to_string(size) + " bytes) failed: " + ::std::strerror(errno));
    return make_map(addr, (int)fd, (size_t)size, true, false);   // caller owns fd
}

// byteAt and setByteAt are now defined inline in the header.
// Out-of-line here, each cost a non-inlinable call plus bounds checks per byte (~390 MB/s);
// inlining lifts per-byte access to memory-bandwidth speed (~3.6-3.9x) with no change to the
// byteAt: / setByte:at: Yeet surface. readRange/writeBytes stay out-of-line below (bulk memcpy,
// per-call overhead already negligible).

::Yeet::Core::Bytes MemoryMap::readRange(int64_t offset, int64_t length) const {
    if (!_addr) throw ::Yeet::Core::Exception("MemoryMap: read from a closed mapping");
    // ADV-§5 Low: check with subtraction, not `offset + length`, which overflows
    // (signed UB) near INT64_MAX and could wrap to a value that passes the bound.
    if (offset < 0 || length < 0 || offset > (int64_t)_size || length > (int64_t)_size - offset)
        throw ::Yeet::Core::IndexOutOfBoundsException(offset, (int64_t)_size);
    ::Yeet::Core::Bytes out((size_t)length);
    if (length > 0) ::memcpy(out._buf.data(), (const char*)_addr + offset, (size_t)length);
    return out;
}

void MemoryMap::writeBytes(const ::Yeet::Core::Bytes& b, int64_t offset) {
    if (!_addr) throw ::Yeet::Core::Exception("MemoryMap: write to a closed mapping");
    if (!_writable) throw ::Yeet::Core::Exception("MemoryMap.writeBytes: mapping is read-only");
    // ADV-§5 Low: subtraction-based bound (see readRange) to avoid signed overflow.
    if (offset < 0 || offset > (int64_t)_size || (int64_t)b._buf.size() > (int64_t)_size - offset)
        throw ::Yeet::Core::IndexOutOfBoundsException(offset, (int64_t)_size);
    if (!b._buf.empty()) ::memcpy((char*)_addr + offset, b._buf.data(), b._buf.size());
}

// msync's result was dropped — a write-back that failed (disk full,
// I/O error) looked like one that worked, and this call is the only place it is reported.
void MemoryMap::sync() {
    if (_addr && _writable && ::msync(_addr, _size, MS_SYNC) != 0)
        throw ::Yeet::Core::Exception(::std::string("MemoryMap.sync: writing the mapping back failed: ") + ::std::strerror(errno));
}

bool MemoryMap::get_isShrinkProof() const {
    if (_fd < 0) return false;
    int seals = ::fcntl(_fd, F_GET_SEALS);
    return seals >= 0 && (seals & F_SEAL_SHRINK) != 0;
}

void MemoryMap::close() {
    if (_addr) { ::munmap(_addr, _size); _addr = nullptr; }
    if (_fd >= 0 && _ownsFd) { ::close(_fd); }
    _fd = -1;
}

}  // namespace Yeet::System::Memory
