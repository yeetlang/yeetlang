// yeet_foundation_stream.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_stream.h"

#include <cerrno>
#include <cstring>
#include <string>

namespace Yeet::Foundation::Stream {

FileStream::FileStream(const ::std::string& path, bool append ) {
        // open stops reading a path at its first NUL, so
        // "<dir>/app.log\0.txt" opened — and truncated — "<dir>/app.log", a different file
        // from the one the String names. Same refusal as the OS module's file calls (F-2).
        if (path.find('\0') != ::std::string::npos)
            throw ::Yeet::Core::FilesystemException(::std::string(path.c_str()), "Path contains a NUL byte");
        auto mode = ::std::ios::binary | ::std::ios::out;
        if (append) mode |= ::std::ios::app; else mode |= ::std::ios::trunc;
        // W-3: unbuffered. Every write is flushed before it returns anyway, and a buffer would
        // keep the bytes of a FAILED write and send them along with the next one — a caller
        // that retried after the exception would write its data twice.
        _ofs.rdbuf()->pubsetbuf(nullptr, 0);
        _ofs.open(path, mode);
        if (!_ofs.is_open()) throw ::Yeet::Core::FilesystemException(path, "Cannot open for writing");
        _path = path;
    }

// see the header.
void FileStream::write(const ::Yeet::Core::YeetBytes& data) {
        if (_closed) throw ::Yeet::Core::HandleClosedException("FileStream");
        if (!data.empty()) _ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<::std::streamsize>(data.size()));
        _ofs.flush();  // durable on return, matching File::write/writeBytes
        if (_ofs.fail()) {
            _ofs.clear();          // the next write is judged on its own (space may have been freed)
            throw ::Yeet::Core::FilesystemException(_path, "FileStream write: the data was not fully written (disk full or I/O error)");
        }
    }

void FileStream::flush() {
        if (_closed) throw ::Yeet::Core::HandleClosedException("FileStream");
        _ofs.flush();
        if (_ofs.fail()) {
            _ofs.clear();
            throw ::Yeet::Core::FilesystemException(_path, "FileStream flush: the data was not fully written (disk full or I/O error)");
        }
    }

void FileStream::close() {
        if (_closed) return;       // closing twice is fine
        _closed = true;
        _ofs.close();              // flushes what is left
        if (_ofs.fail())
            throw ::Yeet::Core::FilesystemException(_path, "FileStream close: the last data was not fully written (disk full or I/O error)");
    }

void NetworkStream::write(const ::Yeet::Core::YeetBytes& data) {
        // a write that cannot be completed raises. It used
        // to return as if it had worked — after close, and when the peer had gone.
        if (_fd < 0) throw ::Yeet::Core::HandleClosedException("NetworkStream");
        if (data.empty()) return;
        size_t sent = 0;
        while (sent < data.size()) {
            ssize_t n = ::send(_fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
            if (n > 0) { sent += static_cast<size_t>(n); continue; }
            // every failure used to end the write, including the two
            // that are not failures — a signal arriving mid-send (EINTR) and a non-blocking
            // socket whose buffer is full for the moment (EAGAIN). Either one cut a message
            // off part-way through, to a peer that is alive and reading, without a word.
            // Retried now.
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (::Yeet::Core::rt::yeet_blocking_wait(_fd, POLLOUT, -1) >= 0) continue;
            }
            const int err = n < 0 ? errno : EPIPE;     // send() answering 0 for a non-empty buffer: treat as gone
            throw ::Yeet::Core::Exception("NetworkStream write: " + ::std::to_string(sent) + " of " + ::std::to_string(data.size())
                                          + " bytes sent: " + ::std::strerror(err));
        }
    }

}  // namespace Yeet::Foundation::Stream
