// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once
// yeet_core_fd.h — ADV sweep (fd hygiene). One place that owns the policy "every file
// descriptor this runtime opens is close-on-exec", so a file or socket the
// process holds open cannot leak into a child it spawns. The ::open/::socket/
// ::accept/fopen sites were scattered across modules and each had to remember
// O_CLOEXEC — some did, some did not, which is exactly how the fd-leak regressed.
// Route fd creation through these helpers and the policy lives in one module.
//
// These cover the runtime's OWN descriptors. Descriptors opened INSIDE linked C
// libraries (OpenSSL, SQLite, libcurl, Blend2D, xcb, …) are out of reach here;
// the Process spawner closes those in the child with close_range() as a
// belt-and-suspenders backstop. Use both.
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <cerrno>
#include <cstdio>
#include <string>

namespace Yeet::Core {

/// Set FD_CLOEXEC on an already-open descriptor (for a site that cannot pass a
/// CLOEXEC flag at creation, e.g. an fd handed back by a library). Returns fd.
inline int yeet_set_cloexec(int fd) {
    if (fd < 0) {
        return fd;
    }
    int flags = ::fcntl(fd, F_GETFD);
    if (flags != -1) {
        ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
    return fd;
}

/// open(2) with O_CLOEXEC always set.
inline int yeet_open(const char* path, int flags, mode_t mode = 0) {
    return ::open(path, flags | O_CLOEXEC, mode);
}

/// socket(2) with SOCK_CLOEXEC always set.
inline int yeet_socket(int domain, int type, int protocol) {
    return ::socket(domain, type | SOCK_CLOEXEC, protocol);
}

/// accept(2) as accept4 with SOCK_CLOEXEC, so an accepted connection is not
/// inherited by a later child. Falls back to accept + fcntl where accept4 is
/// unavailable (errno ENOSYS on a very old kernel).
inline int yeet_accept(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
#if defined(__linux__)
    int fd = ::accept4(sockfd, addr, addrlen, SOCK_CLOEXEC);
    if (fd >= 0 || errno != ENOSYS) {
        return fd;
    }
#endif
    return yeet_set_cloexec(::accept(sockfd, addr, addrlen));
}

/// pipe(2) as pipe2 with O_CLOEXEC on both ends.
inline int yeet_pipe(int fds[2]) {
#if defined(__linux__)
    return ::pipe2(fds, O_CLOEXEC);
#else
    if (::pipe(fds) != 0) return -1;
    yeet_set_cloexec(fds[0]); yeet_set_cloexec(fds[1]); return 0;
#endif
}

/// fopen(3) with the "e" (O_CLOEXEC) mode extension, and FD_CLOEXEC set by hand
/// on the underlying descriptor for libc implementations that ignore "e".
inline ::std::FILE* yeet_fopen(const char* path, const char* mode) {
    ::std::string m(mode);
    if (m.find('e') == ::std::string::npos) {
        m += 'e';
    }
    ::std::FILE* f = ::fopen(path, m.c_str());
    if (f) {
        yeet_set_cloexec(::fileno(f));
    }
    return f;
}

} // namespace Yeet::Core
