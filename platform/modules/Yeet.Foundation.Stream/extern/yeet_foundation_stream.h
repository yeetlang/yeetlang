// yeet_foundation_stream.h — Yeet Standard Library: Yeet.Foundation.Stream
// Yeet usage: import Yeet.Foundation.Stream: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Stream. Compiles on its own after yeet_core.h.
//
// The abstract Stream base class and ConsoleStream live in yeet_core.h
// so they are always available. This module provides concrete file, buffer,
// network, and null stream implementations.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"

// System headers — included at global scope, never inside a namespace.
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only). Defined AFTER the
// includes so that a marked-module include that #undefs YEET_API at its end (R3)
// cannot remove ours — the convention for every module that includes another marked one.
// Return nullability (null-safety, Option A): the stub sets "derive_ptr_nullability", so a
// return's nullability is carried by its C++ TYPE — a bare ::std::shared_ptr<T> return is
// nullable (`T?`), a ::Yeet::Core::NonNull<T> return is non-optional (`T`). The three stream
// factories construct their stream (the FileStream ctor throws if the file cannot be opened),
// so all are NonNull.
#if defined(YEET_GENERATING)
  #define YEET_API  [[clang::annotate("yeet:api")]]
#else
  #define YEET_API
#endif

namespace Yeet::Foundation::Stream {


class FileStream : public ::Yeet::Core::Stream {
public:
    ::std::ofstream _ofs;
    ::std::string _path;       // for the error a failed write reports
    bool _closed = false;
    explicit FileStream(const ::std::string& path, bool append = false);
    /// A file stream that writes from the start, truncating any existing file. Writing raises a FilesystemException if the data cannot be written (a full disk, an I/O error) and a HandleClosedException after close.
    YEET_API static ::Yeet::Core::NonNull<FileStream> openForWriting(const ::std::string& p) { return ::std::make_shared<FileStream>(p, false); }
    /// A file stream that appends to the end of an existing file. Writing raises a FilesystemException if the data cannot be written (a full disk, an I/O error) and a HandleClosedException after close.
    YEET_API static ::Yeet::Core::NonNull<FileStream> openForAppending(const ::std::string& p) { return ::std::make_shared<FileStream>(p, true); }
    // Review : a write that fails raises. These three used
    // to ignore the stream's state, so a full disk lost the data without a word, and a
    // write after close did nothing. Now: FilesystemException when the bytes could not be
    // written (as File write:toFile: does), HandleClosedException after close. close itself
    // may be called again.
    void write(const ::Yeet::Core::YeetBytes& data) override;
    void flush() override;
    void close() override;
};

class BufferStream : public ::Yeet::Core::Stream {
public:
    ::Yeet::Core::YeetBytes _buf;
    static ::std::shared_ptr<BufferStream> init() { return ::std::make_shared<BufferStream>(); }
    void write(const ::Yeet::Core::YeetBytes& data) override { _buf.insert(_buf.end(), data.begin(), data.end()); }
    ::Yeet::Core::YeetBytes get_contents() const { return _buf; }
    /// Everything written to the buffer so far, decoded as text.
    YEET_API ::std::string get_contentsAsText() const { return ::std::string(_buf.begin(), _buf.end()); }
    void clear() { _buf.clear(); }
};

class NullStream : public ::Yeet::Core::Stream {
public:
    static ::std::shared_ptr<NullStream> init() { return ::std::make_shared<NullStream>(); }
    void write(const ::Yeet::Core::YeetBytes&) override {}
};

class NetworkStream : public ::Yeet::Core::Stream {
public:
    int _fd = -1;
    explicit NetworkStream(int fd) : _fd(fd) {}
    /// A stream over an already-open file descriptor, such as a socket. Raises if the descriptor is negative. Writing raises if the bytes cannot all be sent (the peer has gone, the connection failed) and a HandleClosedException after close.
    YEET_API static ::Yeet::Core::NonNull<NetworkStream> fromFd(int64_t fd) {
        // W-3: a negative descriptor made a stream that accepted every write and sent nothing.
        if (fd < 0) throw ::Yeet::Core::Exception("NetworkStream fromFd: the descriptor is negative (" + ::std::to_string(fd) + ")");
        return ::std::make_shared<NetworkStream>(::Yeet::Core::yeet_narrow_int(fd, "NetworkStream fromFd: fd")); }   // §9
    void write(const ::Yeet::Core::YeetBytes& data) override;
    void close() override { if (_fd >= 0) { ::close(_fd); _fd = -1; } }
};


}  // namespace Yeet::Foundation::Stream

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
