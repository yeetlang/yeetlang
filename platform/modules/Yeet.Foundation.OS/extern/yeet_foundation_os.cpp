// yeet_foundation_os.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_os.h"   // brings in yeet_foundation_eventloop.h (OS depends on it)

#include <sys/timerfd.h>   // A.4: after:do: one-shot timerfd

#include <sys/stat.h>   // FS-3: stat/lstat metadata
#include <cstring>      // strerror
#include <cerrno>       // errno
#include <unistd.h>     // PROC-1: fork/execvp/pipe/dup2/read/write/close/chdir
#include <sys/syscall.h> // ADV sweep: SYS_close_range for post-fork fd scrub
#include <sys/ioctl.h>   // TERM-8: TIOCSCTTY / TIOCSWINSZ for the pseudo-terminal
#include <termios.h>     // TERM-8: struct winsize
extern char** environ;  // PROC-4: the inherited environment, copied before the fork
#include <sys/wait.h>   // PROC-1: waitpid
#include <chrono>
#include <poll.h>       // PROC-1: poll for stdout/stderr draining
#include <csignal>      // PROC-1: kill, SIGTERM/SIGKILL
#include <sys/file.h>   // FS-5: flock advisory locks (LOCK_EX/SH/UN/NB)
#include <fcntl.h>      // FS-5/7: open, O_RDWR/O_CREAT/O_RDONLY/O_DIRECTORY
#include <cstdlib>      // FS-7: mkstemp, mkdtemp, getenv
#include <cstdio>       // FS-7: rename
#include <vector>
#include <sys/sysinfo.h>   // PROC-3: sysinfo (memory, uptime, load)
#include <pwd.h>           // PROC-3: getpwuid
#include <sys/inotify.h>   // FS-6: inotify_init1 / inotify_add_watch
#include <dirent.h>        // PROC-3: /proc scan
#include <ifaddrs.h>       // PROC-5: getifaddrs (System.localAddresses)
#include <net/if.h>        // PROC-5: IFF_UP / IFF_LOOPBACK
#include <arpa/inet.h>     // PROC-5: inet_ntop
#include <sys/select.h>    // FS-6: timed wait on the inotify fd

// SCM_RIGHTS fd passing for UnixSocket (NET-3; moved from the Sockets module).
// UnixSocket::sendFd/receiveFd delegate to these.
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/select.h>
#include <cstddef>
#include <cstring>
namespace {
int yeet_uds_send_fd_(int sock, int fd) {
    char dummy = 'F';
    struct iovec iov; iov.iov_base = &dummy; iov.iov_len = 1;
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    std::memset(&u, 0, sizeof(u));
    struct msghdr msg; std::memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = u.buf; msg.msg_controllen = sizeof(u.buf);
    struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cm), &fd, sizeof(int));
    return (int)::sendmsg(sock, &msg, MSG_NOSIGNAL);
}
int yeet_uds_recv_fd_(int sock) {
    char dummy;
    struct iovec iov; iov.iov_base = &dummy; iov.iov_len = 1;
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    std::memset(&u, 0, sizeof(u));
    struct msghdr msg; std::memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = u.buf; msg.msg_controllen = sizeof(u.buf);
    // MSG_CMSG_CLOEXEC: a descriptor received from a peer must not leak into programs this one starts
    ssize_t got;
    do { got = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC); } while (got < 0 && errno == EINTR);
    if (got <= 0) return -1;
    for (struct cmsghdr* cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
            int rfd; std::memcpy(&rfd, CMSG_DATA(cm), sizeof(int));
            return rfd;
        }
    return -1;
}
}  // namespace

namespace Yeet::Foundation::OS {

// Static member definition
::std::vector<::std::string> OS::_yeet_os_args;

// One text write, start to finish, checked (F-3): open, write, flush, close — and a
// failure at any step raises. `f << text` alone returned normally on a full disk.
static void _write_whole_file(const ::std::string& text, const ::std::string& path) {
    detail::require_path(path, "write:toFile:");
    ::std::ofstream f(path);
    if (!f.is_open()) throw ::Yeet::Core::FilesystemException(path, ::std::string("Cannot open file for writing: ") + ::std::strerror(errno));
    f << text;
    f.flush();
    bool ok = !f.fail();
    f.close();
    if (!ok || f.fail()) throw ::Yeet::Core::FilesystemException(path, "write:toFile: the text was not fully written (disk full or I/O error)");
}

::std::string File::readAll(const ::std::string& path) {
        detail::require_path(path, "readAll");
        // ADV-§5: cap the read so a pathologically large file can't exhaust memory.
        static const ::std::uintmax_t YEET_FILE_READ_MAX = 512ull * 1024 * 1024; // 512 MiB
        ::std::error_code _ec;
        if (::std::filesystem::is_directory(path, _ec))
            throw ::Yeet::Core::FilesystemException(path, "readAll: is a directory");
        ::std::uintmax_t known_sz = 0; bool have_sz = false;
        if (::std::filesystem::is_regular_file(path, _ec)) {
            auto _sz = ::std::filesystem::file_size(path, _ec);
            if (!_ec) { known_sz = _sz; have_sz = true; if (_sz > YEET_FILE_READ_MAX)
                throw ::Yeet::Core::FilesystemException(path, "readAll: file exceeds the maximum read size (512 MiB)"); }
        }
        ::std::ifstream f(path, ::std::ios::binary);
        if (!f.is_open()) throw ::Yeet::Core::FileNotFoundException(path);
        try {
            // O-2: reserve by size and block-read, instead of per-char istreambuf_iterator.
            ::std::string out;
            if (have_sz) out.reserve(static_cast<::std::size_t>(known_sz));
            char chunk[65536];
            while (f.read(chunk, sizeof(chunk)) || f.gcount() > 0)
                out.append(chunk, static_cast<::std::size_t>(f.gcount()));
            return out;
        } catch (const ::std::ios_base::failure& e) {   // F-1: a read error is a FilesystemException
            throw ::Yeet::Core::FilesystemException(path, ::std::string("readAll: ") + e.what());
        }
    }

int64_t File::modifiedTime(const ::std::string& path) {
        // POSIX stat: st_mtime is already a Unix timestamp. Don't use
        // std::filesystem::last_write_time here: under C++17 its clock epoch is
        // unspecified (libstdc++ counts from 2174-01-01), so time_since_epoch()
        // was ~6.4e9 s off and disagreed with [File stat:].modifiedTime.
        struct ::stat st;
        if (!detail::path_ok(path) || ::stat(path.c_str(), &st) != 0) return 0;
        return static_cast<int64_t>(st.st_mtime);
    }

void File::delete_file(const ::std::string& path) {
        detail::require_path(path, "delete");
        // F-4: ask about the entry itself, not what it points to — a symlink whose target
        // is gone could not be deleted ("File not found"). And remove() reports failure by
        // throwing a native exception (a directory that is not empty) unless given an
        // error_code.
        ::std::error_code ec;
        auto st = ::std::filesystem::symlink_status(path, ec);
        if (ec && st.type() != ::std::filesystem::file_type::not_found) detail::fs_fail(path, "Cannot delete", ec);
        if (!::std::filesystem::exists(st)) throw ::Yeet::Core::FileNotFoundException(path);
        ec.clear();
        ::std::filesystem::remove(path, ec);
        if (ec) detail::fs_fail(path, "Cannot delete", ec);
    }

void File::write_toFile(const ::std::string& text, const ::std::string& path) { _write_whole_file(text, path); }

::std::vector<::std::string> File::list(const ::std::string& path) {
        detail::require_path(path, "list");
        ::std::vector<::std::string> result;
        ::std::error_code ec;
        ::std::filesystem::directory_iterator it(path, ec), end;
        if (ec) detail::fs_fail(path, "Cannot list directory", ec);
        for (; it != end; it.increment(ec)) {
            if (ec) detail::fs_fail(path, "Cannot list directory", ec);
            result.push_back(it->path().filename().string());
        }
        if (ec) detail::fs_fail(path, "Cannot list directory", ec);
        return result;
    }

// File::open*, FileLock::lock*, Process::start* are declared NonNull<T> (null-safety,
// Option A): each throws on failure or always constructs its result, never null — and
// the return type now says so in a form the compiler checks.
::Yeet::Core::NonNull<File> File::open(const ::std::string& path) {
        detail::require_path(path, "open");
        { ::std::error_code ec; if (::std::filesystem::is_directory(path, ec)) throw ::Yeet::Core::FilesystemException(path, "open: is a directory"); }
        auto f = ::std::make_shared<File>();
        f->_path = path;
        f->_stream.open(path, ::std::ios::in);
        if (!f->_stream.is_open()) throw ::Yeet::Core::FileNotFoundException(path);
        f->_is_open = true;
        return f;
    }

::Yeet::Core::NonNull<File> File::openForWriting(const ::std::string& path) {
        detail::require_path(path, "openForWriting");
        auto f = ::std::make_shared<File>();
        f->_path = path;
        f->_stream.open(path, ::std::ios::out | ::std::ios::trunc);
        // F-3: the result of the open was never looked at. With a missing directory or no
        // permission this returned a handle that said isOpen and swallowed every write.
        if (!f->_stream.is_open()) throw ::Yeet::Core::FilesystemException(path, ::std::string("Cannot open file for writing: ") + ::std::strerror(errno));
        f->_is_open = true;
        return f;
    }

::Yeet::Core::NonNull<File> File::openForAppending(const ::std::string& path) {
        detail::require_path(path, "openForAppending");
        auto f = ::std::make_shared<File>();
        f->_path = path;
        f->_stream.open(path, ::std::ios::out | ::std::ios::app);
        if (!f->_stream.is_open()) throw ::Yeet::Core::FilesystemException(path, ::std::string("Cannot open file for appending: ") + ::std::strerror(errno));   // F-3
        f->_is_open = true;
        return f;
    }

::std::optional<::std::string> File::readLine() {
        ::std::string line;
        if (::std::getline(_stream, line)) return line;
        return ::std::nullopt;
    }

::std::vector<::std::string> File::readLines() {
        ::std::vector<::std::string> result;
        ::std::string line;
        while (::std::getline(_stream, line)) result.push_back(line);
        return result;
    }

// ── FS-1: binary surface ──────────────────────────────────────────────────
// On Linux text/binary fstream modes are identical at the libc layer, so the
// existing handles (opened in text mode) carry raw bytes faithfully, including
// 0x00 and 0xFF. We use stream read()/write() + gcount() directly.

::Yeet::Core::Bytes File::readAllBytes() {
        ::std::vector<char> buf;
        char chunk[65536];
        while (true) {
            _stream.read(chunk, sizeof(chunk));
            if (_stream.bad()) throw ::Yeet::Core::FilesystemException(_path, "readAllBytes: I/O error");
            ::std::streamsize got = _stream.gcount();
            if (got > 0) buf.insert(buf.end(), chunk, chunk + got);
            if (got < static_cast<::std::streamsize>(sizeof(chunk))) {
                // A short read sets failbit alongside eofbit; clear failbit so the
                // handle stays usable, but keep eofbit to mark end-of-stream.
                _stream.clear(_stream.rdstate() & ~::std::ios::failbit);
                break;
            }
        }
        return ::Yeet::Core::Bytes(buf.data(), buf.size());
    }

::Yeet::Core::Bytes File::readBytes(int64_t n) {
        if (n < 0) throw ::Yeet::Core::FilesystemException(_path, "readBytes: negative count");
        if (n == 0) return ::Yeet::Core::Bytes();
        // F-5: read in pieces. The buffer used to be allocated at the size asked for before
        // a byte was read, so "up to n" with a large n was a std::bad_alloc on a small file.
        ::std::vector<char> tmp;
        int64_t got = 0;
        while (got < n) {
            const size_t want = static_cast<size_t>(::std::min<int64_t>(n - got, 1 << 20));
            tmp.resize(static_cast<size_t>(got) + want);
            _stream.read(tmp.data() + got, static_cast<::std::streamsize>(want));
            if (_stream.bad()) throw ::Yeet::Core::FilesystemException(_path, "readBytes: I/O error");
            const ::std::streamsize piece = _stream.gcount();
            got += piece;
            if (piece < static_cast<::std::streamsize>(want)) { _stream.clear(_stream.rdstate() & ~::std::ios::failbit); break; }
        }
        return ::Yeet::Core::Bytes(tmp.data(), static_cast<size_t>(got));
    }

void File::writeBytes(const ::Yeet::Core::Bytes& b) {
        if (b._buf.empty()) return;
        _stream.write(reinterpret_cast<const char*>(b._buf.data()),
                      static_cast<::std::streamsize>(b._buf.size()));
        _stream.flush();  // durable on return — mirror of write/writeLine
        if (_stream.bad()) throw ::Yeet::Core::FilesystemException(_path, "writeBytes: I/O error");
    }

void File::appendBytes(const ::Yeet::Core::Bytes& b) {
        if (b._buf.empty()) return;
        _stream.seekp(0, ::std::ios::end);
        _stream.write(reinterpret_cast<const char*>(b._buf.data()),
                      static_cast<::std::streamsize>(b._buf.size()));
        _stream.flush();  // durable on return — mirror of write/writeLine
        if (_stream.bad()) throw ::Yeet::Core::FilesystemException(_path, "appendBytes: I/O error");
    }

// ── FS-2: random access ───────────────────────────────────────────────────
// fstream wraps a single filebuf, so the get and put offsets are one shared
// position; we move both heads to stay explicit and clear stale EOF/fail state
// first so a reposition after a read that hit EOF still takes effect.

void File::seek(int64_t offset) { seek_whence(offset, 0); }

void File::seek_whence(int64_t offset, int64_t whence) {
        ::std::ios_base::seekdir dir;
        if (whence == 0)      dir = ::std::ios::beg;
        else if (whence == 1) dir = ::std::ios::cur;
        else if (whence == 2) dir = ::std::ios::end;
        else throw ::Yeet::Core::FilesystemException(_path, "seek: invalid whence (0=start, 1=current, 2=end)");
        _stream.clear();
        // fstream wraps a single filebuf, so get and put share one file
        // position. Seek the get head, then resolve the absolute offset and pin
        // the put head to it — re-issuing the *relative* seek on the put head
        // would compound it (e.g. a whence=current move applied twice).
        _stream.seekg(static_cast<::std::streamoff>(offset), dir);
        if (_stream.fail()) throw ::Yeet::Core::FilesystemException(_path, "seek: cannot reposition");
        _stream.seekp(_stream.tellg());
    }

int64_t File::tell() {
        // tellg yields -1 in a fail state; drop a lingering eofbit so a tell
        // right after reading to EOF still reports the real offset.
        _stream.clear(_stream.rdstate() & ~::std::ios::eofbit);
        return static_cast<int64_t>(_stream.tellg());
    }

void File::truncate(int64_t length) {
        if (length < 0) throw ::Yeet::Core::FilesystemException(_path, "truncate: negative length");
        // Flush buffered writes before resizing so they aren't lost, then resize
        // by path (no raw fd needed — that arrives with FFI-2). Clear EOF after,
        // since a shrink can leave the offset past the new end.
        _stream.flush();
        ::std::error_code ec;
        ::std::filesystem::resize_file(_path, static_cast<::std::uintmax_t>(length), ec);
        if (ec) throw ::Yeet::Core::FilesystemException(_path, "truncate: " + ec.message());
        _stream.clear();
    }

// ── FS-3: metadata (stat/lstat) ───────────────────────────────────────────

static FileInfo _fileinfo_from(const struct ::stat& st) {
        FileInfo fi;
        fi._size  = static_cast<int64_t>(st.st_size);
        fi._mtime = static_cast<int64_t>(st.st_mtime);
        fi._atime = static_cast<int64_t>(st.st_atime);
        fi._ctime = static_cast<int64_t>(st.st_ctime);
        fi._mode  = static_cast<int64_t>(st.st_mode & 07777);
        fi._uid   = static_cast<int64_t>(st.st_uid);
        fi._gid   = static_cast<int64_t>(st.st_gid);
        fi._inode = static_cast<int64_t>(st.st_ino);
        fi._isFile    = S_ISREG(st.st_mode);
        fi._isDir     = S_ISDIR(st.st_mode);
        fi._isSymlink = S_ISLNK(st.st_mode);
        return fi;
    }

FileInfo File::stat(const ::std::string& path) {
    detail::require_path(path, "stat");
        struct ::stat st{};
        if (::stat(path.c_str(), &st) != 0)
            throw ::Yeet::Core::FilesystemException(path, ::std::string("stat: ") + ::std::strerror(errno));
        return _fileinfo_from(st);
    }

FileInfo File::lstat(const ::std::string& path) {
    detail::require_path(path, "lstat");
        struct ::stat st{};
        if (::lstat(path.c_str(), &st) != 0)
            throw ::Yeet::Core::FilesystemException(path, ::std::string("lstat: ") + ::std::strerror(errno));
        return _fileinfo_from(st);
    }

// ── FS-4: permissions, ownership, symlinks ────────────────────────────────────
void File::setMode(const ::std::string& path, int64_t mode) {
    detail::require_path(path, "chmod");
    if (::chmod(path.c_str(), static_cast<mode_t>(mode)) != 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("chmod: ") + ::std::strerror(errno));
}

void File::setOwner(const ::std::string& path, int64_t uid, int64_t gid) {
    detail::require_path(path, "chown");
    if (::chown(path.c_str(), static_cast<uid_t>(uid), static_cast<gid_t>(gid)) != 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("chown: ") + ::std::strerror(errno));
}

void File::createSymlink(const ::std::string& target, const ::std::string& linkPath) {
    detail::require_path(target, "createSymlink");
    detail::require_path(linkPath, "createSymlink");
    if (::symlink(target.c_str(), linkPath.c_str()) != 0)
        throw ::Yeet::Core::FilesystemException(linkPath, ::std::string("symlink: ") + ::std::strerror(errno));
}

::std::string File::readSymlink(const ::std::string& path) {
    detail::require_path(path, "readlink");
    // a fixed 4096-byte buffer silently truncated a longer
    // target to a different, valid-looking path — readlink does not report truncation,
    // it just fills the buffer. Grow until the whole target fits; a return shorter than
    // the buffer is the signal that nothing was cut.
    for (size_t cap = 4096; cap <= (1u << 20); cap *= 2) {
        ::std::vector<char> buf(cap);
        ssize_t n = ::readlink(path.c_str(), buf.data(), buf.size());
        if (n < 0)
            throw ::Yeet::Core::FilesystemException(path, ::std::string("readlink: ") + ::std::strerror(errno));
        if (static_cast<size_t>(n) < buf.size())
            return ::std::string(buf.data(), static_cast<size_t>(n));
    }
    throw ::Yeet::Core::FilesystemException(path, "readlink: the symlink target is too long (over 1 MiB)");
}

void File::createHardlink(const ::std::string& target, const ::std::string& linkPath) {
    detail::require_path(target, "createHardlink");
    detail::require_path(linkPath, "createHardlink");
    if (::link(target.c_str(), linkPath.c_str()) != 0)
        throw ::Yeet::Core::FilesystemException(linkPath, ::std::string("link: ") + ::std::strerror(errno));
}

// ── FS-5: advisory file locking (flock) ───────────────────────────────────────
static ::std::shared_ptr<FileLock> _flock_acquire(const ::std::string& path, int op, bool nonblock) {
    detail::require_path(path, "lock");
    int fd = ::Yeet::Core::yeet_open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("lock: open: ") + ::std::strerror(errno));
    int flags = op | (nonblock ? LOCK_NB : 0);
    if (::flock(fd, flags) != 0) {
        int e = errno;
        ::close(fd);
        if (nonblock && (e == EWOULDBLOCK || e == EAGAIN)) return nullptr;  // contended
        throw ::Yeet::Core::FilesystemException(path, ::std::string("lock: flock: ") + ::std::strerror(e));
    }
    auto lk = ::std::make_shared<FileLock>();
    lk->_fd = fd;
    lk->_path = path;
    lk->_held = true;
    return lk;
}

// blocking acquire: _flock_acquire(nonblock=false) throws on every failure, never null
::Yeet::Core::NonNull<FileLock> FileLock::lockExclusive(const ::std::string& path)    { return _flock_acquire(path, LOCK_EX, false); }
::Yeet::Core::NonNull<FileLock> FileLock::lockShared(const ::std::string& path)       { return _flock_acquire(path, LOCK_SH, false); }
::std::shared_ptr<FileLock> FileLock::tryLockExclusive(const ::std::string& path) { return _flock_acquire(path, LOCK_EX, true); }
::std::shared_ptr<FileLock> FileLock::tryLockShared(const ::std::string& path)    { return _flock_acquire(path, LOCK_SH, true); }

void FileLock::release() {
    if (_fd >= 0) {
        if (_held) ::flock(_fd, LOCK_UN);
        ::close(_fd);
        _fd = -1;
    }
    _held = false;
}

// ── FS-7: durable + atomic writes, temp files ─────────────────────────────────
static ::std::string _tmpdir() {
    const char* td = ::getenv("TMPDIR");
    return (td && *td) ? ::std::string(td) : ::std::string("/tmp");
}

::std::string File::makeTemp() {
    ::std::string tmpl = _tmpdir() + "/yeet_XXXXXX";
    ::std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    int fd = ::mkstemp(buf.data());
    if (fd < 0)
        throw ::Yeet::Core::FilesystemException(tmpl, ::std::string("makeTemp: ") + ::std::strerror(errno));
    ::close(fd);
    return ::std::string(buf.data());
}

::std::string File::makeTempDir() {
    ::std::string tmpl = _tmpdir() + "/yeet_XXXXXX";
    ::std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (!::mkdtemp(buf.data()))
        throw ::Yeet::Core::FilesystemException(tmpl, ::std::string("makeTempDir: ") + ::std::strerror(errno));
    return ::std::string(buf.data());
}

void File::fsyncPath(const ::std::string& path) {
    detail::require_path(path, "fsyncPath");
    int fd = ::Yeet::Core::yeet_open(path.c_str(), O_RDONLY);   // read-only fd is sufficient for fsync; also opens dirs
    if (fd < 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("fsync: open: ") + ::std::strerror(errno));
    int r = ::fsync(fd);
    int e = errno;
    ::close(fd);
    if (r != 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("fsync: ") + ::std::strerror(e));
}

// The process umask, read once at load time. umask() is process-global and the only
// way to read it is to set it: `umask(0); umask(um)`. Done later, with lanes running,
// that leaves a window in which another lane's open/mkdir/mkstemp gets its requested
// mode unmasked (typically 0666/0777 — world-writable). Static initialisation runs
// before main, before any lane exists, so this probe is the one safe place for it
//
static const mode_t _startup_umask = [] {
    mode_t um = ::umask(0);
    ::umask(um);
    return um;
}();

static void _atomic_write(const ::std::string& path, const char* data, size_t len) {
    ::std::string dir = File::dirname(path);
    ::std::string tmpl = dir + "/.yeet_atomic_XXXXXX";
    ::std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');

    // Decide the final mode before touching anything. An existing regular file keeps
    // its permission bits, exactly as a plain (non-atomic) write that truncates the
    // same inode would: a secret written 0600 must not come back 0644 because it was
    // rewritten atomically (audit §7). A new file gets 0666 & ~umask, so it looks like
    // a normal write rather than mkstemp's locked-down 0600. Only the permission bits
    // are copied — not setuid/setgid/sticky, which a fresh inode should not inherit.
    mode_t mode;
    struct stat st;
    if (::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode))
        mode = static_cast<mode_t>(st.st_mode & 0777);
    else
        mode = static_cast<mode_t>(0666 & ~_startup_umask);

    int fd = ::mkstemp(buf.data());
    if (fd < 0)
        throw ::Yeet::Core::FilesystemException(path, ::std::string("atomic write: mkstemp: ") + ::std::strerror(errno));
    ::std::string tmp(buf.data());

    auto fail = [&](const char* stage) {
        int e = errno;
        ::close(fd);
        ::unlink(tmp.c_str());
        throw ::Yeet::Core::FilesystemException(path, ::std::string("atomic write: ") + stage + ": " + ::std::strerror(e));
    };

    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, data + off, len - off);
        if (n < 0) { if (errno == EINTR) continue; fail("write"); }
        off += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) fail("fsync");
    // fchmod on the open descriptor, before close: no path-based chmod on the temp
    // name, and the mode is in place before the rename publishes the file.
    if (::fchmod(fd, mode) != 0) fail("fchmod");
    ::close(fd);

    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        int e = errno;
        ::unlink(tmp.c_str());
        throw ::Yeet::Core::FilesystemException(path, ::std::string("atomic write: rename: ") + ::std::strerror(e));
    }

    // fsync the directory so the rename itself survives a crash.
    int dfd = ::Yeet::Core::yeet_open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) { ::fsync(dfd); ::close(dfd); }
}

void File::write_toFileAtomically(const ::std::string& text, const ::std::string& path) {
    detail::require_path(path, "write:toFileAtomically:");
    _atomic_write(path, text.data(), text.size());
}

void File::writeBytes_toFileAtomically(const ::Yeet::Core::Bytes& bytes, const ::std::string& path) {
    detail::require_path(path, "writeBytes:toFileAtomically:");
    _atomic_write(path, reinterpret_cast<const char*>(bytes._buf.data()), bytes._buf.size());
}

// Shared by Args(argv) and [Args parse:].
//   --            end of options: everything after it is positional
//   --key value   option (value must not itself look like a flag)
//   --key         flag (no value follows)
//   -x            flag
//   -             a lone dash is positional (conventionally stdin)
//   "- be brief"  text containing whitespace is never a flag; it's positional
// "-5", "-0.25", "-.5": a value, not a flag, when it follows --key.
static bool _args_is_negative_number(const ::std::string& a) {
    if (a.size() < 2 || a[0] != '-') return false;
    bool digit = false, dot = false;
    for (size_t k = 1; k < a.size(); ++k) {
        if (a[k] >= '0' && a[k] <= '9') digit = true;
        else if (a[k] == '.' && !dot) dot = true;
        else return false;
    }
    return digit;
}
static bool _args_is_flaglike(const ::std::string& a) {
    if (a.size() < 2 || a[0] != '-') return false;
    for (char c : a) if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return false;
    return true;
}

void Args::_parse_from(const ::std::vector<::std::string>& argv, size_t start) {
        bool options_done = false;
        for (size_t i = start; i < argv.size(); ++i) {
            const auto& a = argv[i];
            if (options_done || !_args_is_flaglike(a)) {
                _positionals.push_back(a);
            } else if (a == "--") {
                options_done = true;
            } else if (a[1] == '-') {
                // Second -12-06 (G-3). Two ordinary ways of giving a value were
                // taken for flags, so option:/intOption:or: answered ""/the default without
                // a word: "--count=5" (stored whole, as a flag named "--count=5") and
                // "--count -5" (the negative number looked like a flag).
                const size_t eq = a.find('=');
                if (eq != ::std::string::npos && eq > 2) {
                    _options[a.substr(0, eq)] = a.substr(eq + 1);
                } else if (i + 1 < argv.size() && argv[i+1] != "--" && argv[i+1] != "-"
                           && (!_args_is_flaglike(argv[i+1]) || _args_is_negative_number(argv[i+1]))) {
                    _options[a] = argv[++i];
                } else {
                    _flags.insert(a);
                }
            } else {
                _flags.insert(a);
            }
        }
    }

Args::Args(const ::std::vector<::std::string>& argv) {
        // skip argv[0] (program name), store rest in _raw
        for (size_t i = 1; i < argv.size(); ++i) _raw.push_back(argv[i]);
        _parse_from(argv, 1);
    }

Args Args::parse(const ::std::vector<::std::string>& argv) {
        Args result;
        result._raw = argv;
        result._parse_from(argv, 0);
        return result;
    }

::std::string Args::option(const ::std::string& key) const {
        auto it = _options.find(key);
        return it != _options.end() ? it->second : ::std::string("");
    }

::std::vector<::std::string> Args::rawFrom(int64_t n) const {
        if (n <= 0) return _raw;
        if ((size_t)n >= _raw.size()) return {};
        return ::std::vector<::std::string>(_raw.begin() + n, _raw.end());
    }

::std::optional<::std::string> OS::environment(const ::std::string& key) {
        // no variable has a NUL (or an '=') in its name, so such a key
        // names none — before, `[OS environment:"HOME\0X"]` was cut at the NUL by c_str()
        // and answered with HOME's value. Absent, like any other name that is not set.
        if (key.find('\0') != ::std::string::npos || key.find('=') != ::std::string::npos) return ::std::nullopt;
        const char* val = ::std::getenv(key.c_str());
        if (val) return ::std::string(val);
        return ::std::nullopt;
    }

::std::string OS::executablePath() {
        #if defined(__APPLE__)
            char buf[4096]; uint32_t size = sizeof(buf);
            if (_NSGetExecutablePath(buf, &size) == 0) {
                char resolved[4096];
                if (realpath(buf, resolved)) return ::std::string(resolved);
            }
            return ::std::string("");
        #elif defined(__linux__)
            // grow the buffer so a long path is not silently
            // truncated to a wrong one; "" still means the path could not be read.
            for (size_t cap = 4096; cap <= (1u << 20); cap *= 2) {
                ::std::vector<char> buf(cap);
                ssize_t len = ::readlink("/proc/self/exe", buf.data(), buf.size());
                if (len < 0) return ::std::string("");
                if (static_cast<size_t>(len) < buf.size())
                    return ::std::string(buf.data(), static_cast<size_t>(len));
            }
            return ::std::string("");
        #else
            return _yeet_os_args.empty() ? ::std::string("") : _yeet_os_args[0];
        #endif
    }

// shell: / exec: returned system's raw wait status, not the
// exit status their documentation promises: `exit 3` came back as 768, and a command
// killed by signal 9 as 9 — the same number as `exit 9`. Now: the command's exit status;
// 128 + the signal number when a signal ended it (the shell's own convention); and an
// exception when the shell could not be started at all.
int64_t OS::shell(const ::std::string& command) {
        if (command.find('\0') != ::std::string::npos)
            throw ::Yeet::Core::FilesystemException("<shell>", "shell: the command contains a NUL character");
        int st = ::std::system(command.c_str());
        if (st == -1) throw ::Yeet::Core::FilesystemException("<shell>", ::std::string("shell: cannot start the shell: ") + ::std::strerror(errno));
        if (WIFEXITED(st))   return static_cast<int64_t>(WEXITSTATUS(st));
        if (WIFSIGNALED(st)) return 128 + static_cast<int64_t>(WTERMSIG(st));
        return -1;
    }

// ADV-§5 High / (S-3): `shellCapture:` runs the command line
// through the system shell and captures its stdout. The deprecated `execCapture:`
// alias was removed and its implementation folded in here. Prefer Process (argv,
// no shell) for untrusted input.
::std::string OS::shellCapture(const ::std::string& command) {
        ::std::string result;
        if (command.find('\0') != ::std::string::npos)
            throw ::Yeet::Core::FilesystemException("<shell>", "shellCapture: the command contains a NUL character");
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) throw ::Yeet::Core::FilesystemException("<shell>", ::std::string("shellCapture: cannot start the shell: ") + ::std::strerror(errno));
        char buf[256];
        while (fgets(buf, sizeof(buf), pipe)) result += buf;
        pclose(pipe);
        if (!result.empty() && result.back() == '\n') result.pop_back();
        return result;
    }

void OS::after_do(int64_t ms, ::std::function<void()> fn) {
        // A.4 / L0.4: formerly a detached raw std::thread with by-reference captures
        // (undefined behaviour the moment the scheduling frame returned). Now a
        // one-shot timerfd on the shared EventLoop: the closure runs on the main
        // loop thread when the timer fires, with its captures copied (the manifest
        // slot is marked so codegen copies them). No raw thread, no join, no UB.
        int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (tfd < 0) return;
        struct itimerspec its{};
        if (ms < 0) ms = 0;   // a negative delay made timerfd_settime fail, and the closure never ran
        its.it_value.tv_sec  = ms / 1000;
        its.it_value.tv_nsec = (ms % 1000) * 1000000;
        if (its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0)
            its.it_value.tv_nsec = 1;   // 0 would disarm the timer; fire ASAP instead
        ::timerfd_settime(tfd, 0, &its, nullptr);   // one-shot: it_interval stays zero
        namespace EL = ::Yeet::Foundation::EventLoop;
        // Schedule on the calling lane's loop (created-on), captured so the one-shot
        // unregisters from the SAME loop. current() == shared() at one lane (R4).
        EL::EventLoop* lp = &EL::EventLoop::current();
        lp->addFd(tfd, static_cast<uint32_t>(EL::IoInterest::Read),
            [tfd, fn, lp](uint32_t) {
                uint64_t expirations = 0;
                ssize_t r = ::read(tfd, &expirations, sizeof(expirations));
                (void)r;
                // One-shot: unregister and close BEFORE running the closure, so the
                // closure may schedule another after:do: without fd confusion, and a
                // throwing closure can't leak the fd/registration.
                lp->removeFd(tfd);
                ::close(tfd);
                // A.5 / L1.1: a throwing after:do: closure must not escape the loop.
                if (fn) {
                    try { fn(); }
                    catch (...) { ::Yeet::Core::rt::report_dispatch_exception("OS after:do: closure"); }
                }
            });
    }

void OS::mkdir(const ::std::string& path) {
    detail::require_path(path, "mkdir");
        ::std::error_code ec;
        ::std::filesystem::create_directories(path, ec);
        if (ec) throw ::Yeet::Core::FilesystemException(path, "Cannot create directory: " + ec.message());
    }

::std::vector<::std::string> OS::listDir(const ::std::string& path) {
        detail::require_path(path, "listDir");
        ::std::error_code ec;
        auto st = ::std::filesystem::status(path, ec);
        if (ec && st.type() != ::std::filesystem::file_type::not_found) detail::fs_fail(path, "Cannot list directory", ec);
        if (!::std::filesystem::exists(st))
            throw ::Yeet::Core::FilesystemException(path, "Directory not found");
        if (!::std::filesystem::is_directory(st))
            throw ::Yeet::Core::FilesystemException(path, "Not a directory");
        return File::list(path);
    }

void OS::copyFile(const ::std::string& src, const ::std::string& dst) {
    detail::require_path(src, "copyFile");
    detail::require_path(dst, "copyFile");
        ::std::error_code ec;
        // Second -12-06 (G-2): given a directory this returned normally having
        // copied nothing (std::filesystem::copy without the recursive option). It copies
        // files; a directory is refused by name.
        if (::std::filesystem::is_directory(src, ec))
            throw ::Yeet::Core::FilesystemException(src, "Cannot copy file: is a directory (copyFile:to: copies one file)");
        ec.clear();
        if (::std::filesystem::exists(dst, ec) && ::std::filesystem::equivalent(src, dst, ec)) return;   // onto itself: nothing to do
        ec.clear();
        ::std::filesystem::copy_file(src, dst, ::std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) throw ::Yeet::Core::FilesystemException(src, "Cannot copy file: " + ec.message());
    }

void OS::moveFile(const ::std::string& src, const ::std::string& dst) {
    detail::require_path(src, "moveFile");
    detail::require_path(dst, "moveFile");
        ::std::error_code ec;
        ::std::filesystem::rename(src, dst, ec);
        if (!ec) return;
        // Second -12-06 (G-1): rename(2) cannot cross filesystems, so a move from
        // /tmp to a home directory, or onto a mounted volume, failed with "Invalid
        // cross-device link". Then: copy, and remove the original once the copy is whole.
        if (ec != ::std::errc::cross_device_link)
            throw ::Yeet::Core::FilesystemException(src, "Cannot move file: " + ec.message());
        ec.clear();
        const auto st = ::std::filesystem::symlink_status(src, ec);
        if (ec) throw ::Yeet::Core::FilesystemException(src, "Cannot move file: " + ec.message());
        if (::std::filesystem::is_directory(st)) {
            ::std::filesystem::copy(src, dst, ::std::filesystem::copy_options::recursive | ::std::filesystem::copy_options::copy_symlinks, ec);
            if (ec) { ::std::error_code ig; ::std::filesystem::remove_all(dst, ig); throw ::Yeet::Core::FilesystemException(src, "Cannot move directory: " + ec.message()); }
            ::std::filesystem::remove_all(src, ec);
        } else {
            // into a temporary name beside the destination, then renamed into place: a
            // reader never sees half a file at `dst`
            const ::std::string tmp = dst + ".yeet_move_" + ::std::to_string(::getpid());
            ::std::filesystem::copy(src, tmp, ::std::filesystem::copy_options::copy_symlinks | ::std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec) ::std::filesystem::rename(tmp, dst, ec);
            if (ec) { ::std::error_code ig; ::std::filesystem::remove(tmp, ig); throw ::Yeet::Core::FilesystemException(src, "Cannot move file: " + ec.message()); }
            ::std::filesystem::remove(src, ec);
        }
        if (ec) throw ::Yeet::Core::FilesystemException(src, "Moved, but the original could not be removed: " + ec.message());
    }

void OS::write_toFile(const ::std::string& text, const ::std::string& path) { File::write_toFile(text, path); }

int64_t OS::fileSize(const ::std::string& path) {
        detail::require_path(path, "fileSize");
        ::std::error_code ec;
        auto st = ::std::filesystem::status(path, ec);
        if (ec && st.type() != ::std::filesystem::file_type::not_found) detail::fs_fail(path, "Cannot read file size", ec);
        if (!::std::filesystem::exists(st))
            throw ::Yeet::Core::FilesystemException(path, "File not found");
        auto n = ::std::filesystem::file_size(path, ec);
        if (ec) detail::fs_fail(path, "Cannot read file size", ec);   // a directory, say
        return static_cast<int64_t>(n);
    }

// ---- PROC-1: subprocess implementation ----

Process::~Process() {
    if (_stdin_fd  >= 0) ::close(_stdin_fd);
    if (_stdout_fd >= 0) ::close(_stdout_fd);
    if (_stderr_fd >= 0) ::close(_stderr_fd);
    if (_pty_master >= 0) ::close(_pty_master);   // TERM-8
    // Reap if the child has already exited, to avoid leaving a zombie. Never
    // block in the destructor and never kill the child — that's the caller's job.
    if (!_reaped && _pid > 0) {
        int st = 0;
        if (::waitpid(static_cast<pid_t>(_pid), &st, WNOHANG) == _pid) {
            _status = st;
            _reaped = true;
            _reclaim_terminal();   // PROC-5: a handle dropped after its child exited
        }
    }
}

// PROC-4: the description's constructor and setters.
::Yeet::Core::NonNull<Process> Process::command(const ::std::vector<::std::string>& argv) {
    if (argv.empty())
        throw ::Yeet::Core::FilesystemException("<process>", "Process: argv must not be empty");
    // F-2: execve takes C strings; an argument with a NUL in it would reach the program cut short.
    for (auto& a : argv)
        if (a.find('\0') != ::std::string::npos)
            throw ::Yeet::Core::FilesystemException(detail::path_shown(argv[0]), "Process: an argument contains a NUL character");
    auto p = ::std::make_shared<Process>();
    p->_argv = argv;
    return p;
}
void Process::setDirectory(const ::std::string& dir) { detail::require_path(dir, "Process setDirectory"); _dir = dir; }
void Process::setEnvironment(const ::std::string& name, const ::std::string& value) {
    // F-2, and the shape of an environment entry: "NAME=value" as one C string.
    if (name.empty() || name.find('=') != ::std::string::npos || name.find('\0') != ::std::string::npos || value.find('\0') != ::std::string::npos)
        throw ::Yeet::Core::FilesystemException(detail::path_shown(name), "Process setEnvironment: a name must be non-empty with no '=' and neither name nor value may contain a NUL");
    for (auto& kv : _env) if (kv.first == name) { kv.second = value; return; }
    _env.emplace_back(name, value);
}
void Process::setStdin(Stdio route)  { _route[0] = route; }
void Process::setStdout(Stdio route) { _route[1] = route; }
void Process::setStderr(Stdio route) { _route[2] = route; }
void Process::setTerminalColumns(int64_t cols, int64_t rows) {
    _pty      = true;
    _pty_cols = cols < 1 ? 1 : (cols > 0xffff ? 0xffff : static_cast<int>(cols));
    _pty_rows = rows < 1 ? 1 : (rows > 0xffff ? 0xffff : static_cast<int>(rows));
}

::std::shared_ptr<Process> Process::_captured(const ::std::vector<::std::string>& argv, const ::std::string* dir) {
    auto p = command(argv).shared();
    p->_route[0] = p->_route[1] = p->_route[2] = Stdio::Capture;
    if (dir) p->_dir = *dir;
    return p;
}

void Process::_launch() {
    if (_launched)
        throw ::Yeet::Core::FilesystemException(_argv.empty() ? "<process>" : _argv[0], "Process: already started");
    if (_argv.empty())
        throw ::Yeet::Core::FilesystemException("<process>", "Process: argv must not be empty");
    _launched = true;

    // One pipe per Captured stream: [0] is the read end, [1] the write end.
    int pipes[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
    for (int i = 0; i < 3; ++i) {
        if (_route[i] != Stdio::Capture) continue;
        // ADV-§5 Med: O_CLOEXEC so a concurrently-launched second Process does not
        // inherit this one's pipe fds (which would, e.g., keep a write end open so
        // its reader never sees EOF). The child dup2s the ends it needs onto 0/1/2,
        // which clears CLOEXEC on those — so the child's stdio still survives exec.
        if (::Yeet::Core::yeet_pipe(pipes[i]) != 0) {
            for (int j = 0; j < i; ++j) { if (pipes[j][0] >= 0) ::close(pipes[j][0]); if (pipes[j][1] >= 0) ::close(pipes[j][1]); }
            throw ::Yeet::Core::FilesystemException(_argv[0], "Process: failed to create pipes");
        }
    }
    // /dev/null for the Discarded streams, opened once in the parent (fork-safe: no allocation in the child).
    int devnull = -1;
    if (_route[0] == Stdio::Discard || _route[1] == Stdio::Discard || _route[2] == Stdio::Discard) {
        devnull = ::Yeet::Core::yeet_open("/dev/null", O_RDWR);
        if (devnull < 0) throw ::Yeet::Core::FilesystemException(_argv[0], "Process: cannot open /dev/null");
    }
    // argv and the environment, built BEFORE the fork (the child only dup2s, chdirs and execs).
    ::std::vector<const char*> cargv;
    cargv.reserve(_argv.size() + 1);
    for (auto& a : _argv) cargv.push_back(a.c_str());
    cargv.push_back(nullptr);
    ::std::vector<::std::string> envStore;
    ::std::vector<const char*> cenv;
    if (!_env.empty()) {
        for (char** e = ::environ; e && *e; ++e) {
            ::std::string entry(*e);
            auto eq = entry.find('=');
            ::std::string key = entry.substr(0, eq == ::std::string::npos ? entry.size() : eq);
            bool overridden = false;
            for (auto& kv : _env) if (kv.first == key) { overridden = true; break; }
            if (!overridden) envStore.push_back(entry);
        }
        for (auto& kv : _env) envStore.push_back(kv.first + "=" + kv.second);
        for (auto& e : envStore) cenv.push_back(e.c_str());
        cenv.push_back(nullptr);
    }

    // PROC-5: if a standard stream is INHERITED and is our controlling terminal, the child
    // would otherwise be put in its own process group (setpgid below, ADV-§5) and so become a
    // background job: the kernel then stops it with SIGTTIN/SIGTTOU the moment it touches the
    // terminal, and the parent's wait() hangs for ever. A shell handles this by handing the
    // terminal's foreground to the job; we do the same here. Only when we are currently the
    // foreground group — a backgrounded program must not steal the terminal from whoever holds
    // it. Computed before the fork so the child (which shares this memory) sees the decision.
    int   tty_fd = -1;
    for (int i = 0; i < 3; ++i)
        if (_route[i] == Stdio::Inherit && ::isatty(i)) { tty_fd = i; break; }
    bool  do_tty_handoff = false;
    pid_t saved_pgrp     = -1;
    if (tty_fd >= 0) {
        saved_pgrp = ::tcgetpgrp(tty_fd);
        if (saved_pgrp != -1 && saved_pgrp == ::getpgrp()) do_tty_handoff = true;
    }

    // a pipe on which the child reports that it could not start
    // the program. Its write end is close-on-exec: a successful exec closes it and the
    // parent reads end-of-file; a failed chdir or exec writes what failed and why. Without
    // it a program that does not exist was indistinguishable from one that ran and exited
    // 127 — run:/start: returned normally, though start: is documented to throw.
    int errpipe[2] = {-1, -1};
    if (::Yeet::Core::yeet_pipe(errpipe) != 0) {
        for (auto& pr : pipes) { if (pr[0] >= 0) ::close(pr[0]); if (pr[1] >= 0) ::close(pr[1]); }
        if (devnull >= 0) ::close(devnull);
        throw ::Yeet::Core::FilesystemException(_argv[0], "Process: failed to create pipes");
    }
    pid_t pid = ::fork();
    if (pid < 0) {
        for (auto& pr : pipes) { if (pr[0] >= 0) ::close(pr[0]); if (pr[1] >= 0) ::close(pr[1]); }
        if (devnull >= 0) ::close(devnull);
        ::close(errpipe[0]); ::close(errpipe[1]);
        throw ::Yeet::Core::FilesystemException(_argv[0], "Process: fork failed");
    }

    if (pid == 0) {
        // ---- child: route the three fds, then exec ----
        // ADV-§5 Med: put the child in its own process group so terminate()/kill()
        // can signal the whole tree (the child and any grandchildren it spawns —
        // a make, a shell), not just the direct child. Best-effort.
        ::setpgid(0, 0);
        // PROC-5: make this new group the terminal's foreground group before we exec, so the
        // program is foreground the instant it reads the terminal (closing the race with the
        // parent's own tcsetpgrp below). tcsetpgrp from a background group raises SIGTTOU, so
        // block it across the call. The signal mask is cleared wholesale before exec (PROC-6).
        if (do_tty_handoff) {
            sigset_t ttou, prev;
            ::sigemptyset(&ttou); ::sigaddset(&ttou, SIGTTOU);
            ::sigprocmask(SIG_BLOCK, &ttou, &prev);
            ::tcsetpgrp(tty_fd, ::getpid());
            ::sigprocmask(SIG_SETMASK, &prev, nullptr);
        }
        for (int i = 0; i < 3; ++i) {
            if (_route[i] == Stdio::Capture)      ::dup2(i == 0 ? pipes[0][0] : pipes[i][1], i);
            else if (_route[i] == Stdio::Discard) ::dup2(devnull, i);
            // Inherit: the fd stays exactly what the parent has (a terminal stays a terminal)
        }
        for (auto& pr : pipes) { if (pr[0] >= 0) ::close(pr[0]); if (pr[1] >= 0) ::close(pr[1]); }
        if (devnull >= 0) ::close(devnull);
        // ADV sweep (fd hygiene): drop every other inherited descriptor so nothing
        // the parent held open — a private file, a client socket, an fd opened
        // inside a linked C library — leaks into the child. This is the definitive
        // backstop that covers fds the per-site CLOEXEC helpers can't reach.
        // close_range(2) is Linux 5.9+; fall back to a close loop on older kernels.
        // The error pipe's write end is parked on descriptor 3, close-on-exec, and
        // everything from 4 up is dropped (F-6).
        if (errpipe[1] != 3) { ::dup2(errpipe[1], 3); }
        ::fcntl(3, F_SETFD, FD_CLOEXEC);
        {
            bool closed = false;
#if defined(__linux__) && defined(SYS_close_range)
            if (::syscall(SYS_close_range, (unsigned)4, ~0u, 0) == 0) closed = true;
#endif
            if (!closed) {
                long maxfd = ::sysconf(_SC_OPEN_MAX);
                if (maxfd < 0 || maxfd > 1048576) maxfd = 1048576;
                for (int fd = 4; fd < (int)maxfd; ++fd) ::close(fd);
            }
        }
        // PROC-6: a disposition the runtime forced to SIG_IGN (SIGPIPE, set in the Core prelude
        // and again in Sockets' static initialiser) survives exec, so pipelines that rely on
        // SIGPIPE to stop quietly — every `… | head` — instead print "Broken pipe". Reset it to
        // the default, and clear any inherited signal mask (e.g. a mask left by Signal.waitFor:),
        // right before exec. sigaction/sigemptyset/sigprocmask are async-signal-safe.
        {
            struct sigaction dfl{};
            dfl.sa_handler = SIG_DFL;
            ::sigaction(SIGPIPE, &dfl, nullptr);
            sigset_t empty;
            ::sigemptyset(&empty);
            ::sigprocmask(SIG_SETMASK, &empty, nullptr);
        }
        auto report = [](int stage) {   // async-signal-safe: one write of two ints
            int msg[2] = { stage, errno };
            ssize_t w = ::write(3, msg, sizeof(msg)); (void)w;
        };
        if (!_dir.empty() && ::chdir(_dir.c_str()) != 0) { report(1); ::_exit(126); }
        if (!cenv.empty()) ::execvpe(cargv[0], const_cast<char* const*>(cargv.data()), const_cast<char* const*>(cenv.data()));
        else               ::execvp (cargv[0], const_cast<char* const*>(cargv.data()));
        report(2);
        ::_exit(127);  // exec only returns on failure
    }

    // ---- parent: keep our ends of the captured pipes ----
    if (pipes[0][0] >= 0) ::close(pipes[0][0]);
    if (pipes[1][1] >= 0) ::close(pipes[1][1]);
    if (pipes[2][1] >= 0) ::close(pipes[2][1]);
    if (devnull >= 0) ::close(devnull);
    // F-6: did the program start? End-of-file means the exec succeeded.
    ::close(errpipe[1]);
    int msg[2] = {0, 0};
    ssize_t got;
    do { got = ::read(errpipe[0], msg, sizeof(msg)); } while (got < 0 && errno == EINTR);
    ::close(errpipe[0]);
    if (got == static_cast<ssize_t>(sizeof(msg))) {
        // The child exits right after reporting. It is not waited for here — start: and
        // spawn are non-blocking calls (contract §6.4) — but left to the non-blocking reap
        // in the destructor, after a moment for it to finish exiting.
        for (int spin = 0; spin < 200; ++spin) ::sched_yield();
        _pid = pid;
        if (pipes[0][1] >= 0) ::close(pipes[0][1]);
        if (pipes[1][0] >= 0) ::close(pipes[1][0]);
        if (pipes[2][0] >= 0) ::close(pipes[2][0]);
        // PROC-5: the program never started, so there is nothing to hand the terminal to. The
        // child may have made its (now-dead) group the foreground before exec failed; put the
        // terminal back to whoever held it so the shell is not left pointing at a dead group.
        if (do_tty_handoff) {
            sigset_t ttou, prev;
            ::sigemptyset(&ttou); ::sigaddset(&ttou, SIGTTOU);
            ::sigprocmask(SIG_BLOCK, &ttou, &prev);
            ::tcsetpgrp(tty_fd, saved_pgrp);
            ::sigprocmask(SIG_SETMASK, &prev, nullptr);
        }
        if (msg[0] == 1)
            throw ::Yeet::Core::FilesystemException(detail::path_shown(_dir), ::std::string("Process: cannot enter the working directory: ") + ::std::strerror(msg[1]));
        throw ::Yeet::Core::FilesystemException(detail::path_shown(_argv[0]), ::std::string("Process: cannot run the program: ") + ::std::strerror(msg[1]));
    }
    _pid       = pid;
    _stdin_fd  = pipes[0][1];
    _stdout_fd = pipes[1][0];
    _stderr_fd = pipes[2][0];
    // PROC-5: the program started. Hand it the terminal's foreground group. We race the child's
    // own tcsetpgrp (both name the child's group); setpgid(pid,pid) here closes the fork/exec
    // ordering race. SIGTTOU is blocked because by now the child may already be the foreground
    // group, which would make this a background-group tcsetpgrp. Reclaimed when the child is reaped.
    if (do_tty_handoff) {
        ::setpgid(pid, pid);                       // best-effort; the child sets the same group
        sigset_t ttou, prev;
        ::sigemptyset(&ttou); ::sigaddset(&ttou, SIGTTOU);
        ::sigprocmask(SIG_BLOCK, &ttou, &prev);
        ::tcsetpgrp(tty_fd, pid);
        ::sigprocmask(SIG_SETMASK, &prev, nullptr);
        _tty_fd         = tty_fd;
        _tty_saved_pgrp = saved_pgrp;
        _gave_terminal  = true;
    }
}

// TERM-8: fork/exec into a pseudo-terminal. The child gets a brand-new session with the pty
// slave as its controlling terminal (setsid + TIOCSCTTY, not setpgid — a session leader cannot
// be moved by setpgid), the slave dup2'd onto 0/1/2; the parent keeps the master. The fd sweep,
// the fd-3 error pipe (F-6) and the PROC-6 signal reset carry over from _launch unchanged. PROC-5's
// terminal handoff does not apply: a pty child has its own session, so it is never a background job
// on the parent's terminal.
void Process::_launch_pty() {
    if (_launched)
        throw ::Yeet::Core::FilesystemException(_argv.empty() ? "<process>" : _argv[0], "Process: already started");
    if (_argv.empty())
        throw ::Yeet::Core::FilesystemException("<process>", "Process: argv must not be empty");
    _launched = true;

    // argv and the environment, built BEFORE the fork (the child only dup2s, chdirs and execs).
    ::std::vector<const char*> cargv;
    cargv.reserve(_argv.size() + 1);
    for (auto& a : _argv) cargv.push_back(a.c_str());
    cargv.push_back(nullptr);
    ::std::vector<::std::string> envStore;
    ::std::vector<const char*> cenv;
    if (!_env.empty()) {
        for (char** e = ::environ; e && *e; ++e) {
            ::std::string entry(*e);
            auto eq = entry.find('=');
            ::std::string key = entry.substr(0, eq == ::std::string::npos ? entry.size() : eq);
            bool overridden = false;
            for (auto& kv : _env) if (kv.first == key) { overridden = true; break; }
            if (!overridden) envStore.push_back(entry);
        }
        for (auto& kv : _env) envStore.push_back(kv.first + "=" + kv.second);
        for (auto& e : envStore) cenv.push_back(e.c_str());
        cenv.push_back(nullptr);
    }

    // Open the pty master/slave in the parent. posix_openpt + grantpt + unlockpt is pure libc
    // (no -lutil, unlike forkpty/openpty on older glibc), so the module needs no extra system
    // library and stays portable across glibc versions.
    int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0)
        throw ::Yeet::Core::FilesystemException(_argv[0], ::std::string("Process: cannot open a pseudo-terminal: ") + ::std::strerror(errno));
    if (::grantpt(master) != 0 || ::unlockpt(master) != 0) {
        int e = errno; ::close(master);
        throw ::Yeet::Core::FilesystemException(_argv[0], ::std::string("Process: cannot set up the pseudo-terminal: ") + ::std::strerror(e));
    }
    char sname[256];
    if (::ptsname_r(master, sname, sizeof sname) != 0) {
        int e = errno; ::close(master);
        throw ::Yeet::Core::FilesystemException(_argv[0], ::std::string("Process: cannot name the pseudo-terminal: ") + ::std::strerror(e));
    }
    int slave = ::open(sname, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        int e = errno; ::close(master);
        throw ::Yeet::Core::FilesystemException(_argv[0], ::std::string("Process: cannot open the pseudo-terminal: ") + ::std::strerror(e));
    }
    struct winsize ws{}; ws.ws_col = static_cast<unsigned short>(_pty_cols); ws.ws_row = static_cast<unsigned short>(_pty_rows);
    ::ioctl(master, TIOCSWINSZ, &ws);

    // F-6 error pipe (fd 3), as in _launch.
    int errpipe[2] = {-1, -1};
    if (::Yeet::Core::yeet_pipe(errpipe) != 0) {
        ::close(master); ::close(slave);
        throw ::Yeet::Core::FilesystemException(_argv[0], "Process: failed to create pipes");
    }
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(master); ::close(slave); ::close(errpipe[0]); ::close(errpipe[1]);
        throw ::Yeet::Core::FilesystemException(_argv[0], "Process: fork failed");
    }

    if (pid == 0) {
        // ---- child: new session, slave is the controlling terminal, slave -> 0/1/2 ----
        ::setsid();                       // new session + process group; we are the leader
        ::ioctl(slave, TIOCSCTTY, 0);     // adopt the slave as our controlling terminal
        ::dup2(slave, 0); ::dup2(slave, 1); ::dup2(slave, 2);
        ::close(master);
        if (slave > 2) ::close(slave);
        // F-6 + fd sweep (identical to _launch): error pipe parked cloexec on fd 3, drop 4+.
        if (errpipe[1] != 3) { ::dup2(errpipe[1], 3); }
        ::fcntl(3, F_SETFD, FD_CLOEXEC);
        {
            bool closed = false;
#if defined(__linux__) && defined(SYS_close_range)
            if (::syscall(SYS_close_range, (unsigned)4, ~0u, 0) == 0) closed = true;
#endif
            if (!closed) {
                long maxfd = ::sysconf(_SC_OPEN_MAX);
                if (maxfd < 0 || maxfd > 1048576) maxfd = 1048576;
                for (int fd = 4; fd < (int)maxfd; ++fd) ::close(fd);
            }
        }
        // PROC-6: reset SIGPIPE to default and clear any inherited signal mask before exec.
        {
            struct sigaction dfl{};
            dfl.sa_handler = SIG_DFL;
            ::sigaction(SIGPIPE, &dfl, nullptr);
            sigset_t empty; ::sigemptyset(&empty);
            ::sigprocmask(SIG_SETMASK, &empty, nullptr);
        }
        auto report = [](int stage) { int msg[2] = { stage, errno }; ssize_t w = ::write(3, msg, sizeof(msg)); (void)w; };
        if (!_dir.empty() && ::chdir(_dir.c_str()) != 0) { report(1); ::_exit(126); }
        if (!cenv.empty()) ::execvpe(cargv[0], const_cast<char* const*>(cargv.data()), const_cast<char* const*>(cenv.data()));
        else               ::execvp (cargv[0], const_cast<char* const*>(cargv.data()));
        report(2);
        ::_exit(127);
    }

    // ---- parent ----
    ::close(slave);
    ::close(errpipe[1]);
    int msg[2] = {0, 0};
    ssize_t got;
    do { got = ::read(errpipe[0], msg, sizeof(msg)); } while (got < 0 && errno == EINTR);
    ::close(errpipe[0]);
    if (got == static_cast<ssize_t>(sizeof(msg))) {
        for (int spin = 0; spin < 200; ++spin) ::sched_yield();
        _pid = pid;
        ::close(master);
        if (msg[0] == 1)
            throw ::Yeet::Core::FilesystemException(detail::path_shown(_dir), ::std::string("Process: cannot enter the working directory: ") + ::std::strerror(msg[1]));
        throw ::Yeet::Core::FilesystemException(detail::path_shown(_argv[0]), ::std::string("Process: cannot run the program: ") + ::std::strerror(msg[1]));
    }
    _pid        = pid;
    _pty_master = master;
}

ProcessResult Process::execute() {
    if (_pty) { _launch_pty(); return _runToCompletionPty(shared_from_this()); }
    _launch(); return _runToCompletion(shared_from_this(), nullptr);
}
void Process::spawn() { if (_pty) _launch_pty(); else _launch(); }

::Yeet::Core::NonNull<Process> Process::start(const ::std::vector<::std::string>& argv) {
    auto p = _captured(argv, nullptr); p->_launch(); return p;
}

::Yeet::Core::NonNull<Process> Process::startInDir(const ::std::vector<::std::string>& argv,
                                              const ::std::string& dir) {
    auto p = _captured(argv, &dir); p->_launch(); return p;
}

void Process::writeStdin(const ::Yeet::Core::Bytes& b) {
    if (_stdin_fd < 0) return;
    const uint8_t* data = b._buf.data();
    size_t remaining = b._buf.size();
    while (remaining > 0) {
        ssize_t n = ::write(_stdin_fd, data, remaining);
        if (n <= 0) break;   // EPIPE / closed child — silently stop
        data += n;
        remaining -= static_cast<size_t>(n);
    }
}

void Process::closeStdin() {
    if (_stdin_fd >= 0) { ::close(_stdin_fd); _stdin_fd = -1; }
}

static ::Yeet::Core::Bytes _read_fd_once(int& fd) {
    if (fd < 0) return ::Yeet::Core::Bytes();
    uint8_t buf[4096];
    ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) return ::Yeet::Core::Bytes(reinterpret_cast<const char*>(buf), static_cast<size_t>(n));
    // n == 0 -> EOF; n < 0 -> error. Either way close and report EOF (empty).
    ::close(fd); fd = -1;
    return ::Yeet::Core::Bytes();
}

::Yeet::Core::Bytes Process::readStdout() { return _read_fd_once(_stdout_fd); }
::Yeet::Core::Bytes Process::readStderr() { return _read_fd_once(_stderr_fd); }

// TERM-8: drive a terminal child through the pty master.
void Process::writeInput(const ::Yeet::Core::Bytes& b) {
    if (_pty_master < 0) return;
    const uint8_t* data = b._buf.data();
    size_t remaining = b._buf.size();
    while (remaining > 0) {
        ssize_t n = ::write(_pty_master, data, remaining);
        if (n <= 0) break;   // the child closed the terminal — silently stop
        data += n;
        remaining -= static_cast<size_t>(n);
    }
}

::Yeet::Core::Bytes Process::readOutputTimeout(int64_t ms) {
    if (_pty_master < 0) return ::Yeet::Core::Bytes();
    // Serve the lane while waiting (cooperative), like the console readers.
    int r = ::Yeet::Core::rt::yeet_blocking_wait(_pty_master, POLLIN, ms);
    if (r <= 0) return ::Yeet::Core::Bytes();          // 0 timeout, <0 error
    uint8_t buf[4096];
    ssize_t n = ::read(_pty_master, buf, sizeof(buf));
    if (n > 0) return ::Yeet::Core::Bytes(reinterpret_cast<const char*>(buf), static_cast<size_t>(n));
    // n == 0 (EOF) or n < 0 (EIO once the child has exited and closed the slave): report EOF and
    // close the master so a later call returns empty at once.
    ::close(_pty_master); _pty_master = -1;
    return ::Yeet::Core::Bytes();
}

void Process::resizeTerminalColumns(int64_t cols, int64_t rows) {
    _pty_cols = cols < 1 ? 1 : (cols > 0xffff ? 0xffff : static_cast<int>(cols));
    _pty_rows = rows < 1 ? 1 : (rows > 0xffff ? 0xffff : static_cast<int>(rows));
    if (_pty_master < 0) return;
    struct winsize ws{}; ws.ws_col = static_cast<unsigned short>(_pty_cols); ws.ws_row = static_cast<unsigned short>(_pty_rows);
    ::ioctl(_pty_master, TIOCSWINSZ, &ws);   // the kernel sends SIGWINCH to the child's foreground group
}

bool Process::isRunning() {
    if (_reaped) return false;
    if (_pid <= 0) return false;
    int st = 0;
    pid_t r = ::waitpid(static_cast<pid_t>(_pid), &st, WNOHANG);
    if (r == _pid) { _status = st; _reaped = true; _reclaim_terminal(); return false; }
    return true;   // r == 0 -> still running (r < 0 -> already reaped elsewhere)
}

void Process::_reclaim_terminal() {
    if (!_gave_terminal) return;
    _gave_terminal = false;
    // We are a background group relative to the terminal now (the child held the foreground),
    // so tcsetpgrp would raise SIGTTOU; block it across the call.
    sigset_t ttou, prev;
    ::sigemptyset(&ttou); ::sigaddset(&ttou, SIGTTOU);
    ::sigprocmask(SIG_BLOCK, &ttou, &prev);
    ::tcsetpgrp(_tty_fd, _tty_saved_pgrp);
    ::sigprocmask(SIG_SETMASK, &prev, nullptr);
}

int64_t Process::_reap_blocking() {
    if (!_reaped && _pid > 0) {
        int st = 0;
        for (;;) {
            pid_t r = ::waitpid(static_cast<pid_t>(_pid), &st, WUNTRACED);
            if (r == static_cast<pid_t>(_pid)) {
                // PROC-5: WUNTRACED wakes this wait on a stop instead of hanging it for ever.
                // A run-to-completion API has no job table, so resume a child stopped by an
                // outside SIGTSTP/SIGSTOP (or a Ctrl-Z on an inherited terminal) and keep
                // waiting, rather than leave the caller blocked with no way forward.
                if (WIFSTOPPED(st)) { ::kill(static_cast<pid_t>(_pid), SIGCONT); continue; }
                _status = st;
                _reaped = true;
                break;
            }
            if (r < 0 && errno == EINTR) continue;
            break;   // ECHILD (reaped elsewhere) or another error — stop waiting
        }
    }
    _reclaim_terminal();   // PROC-5: hand the controlling terminal back to us
    if (WIFEXITED(_status))   return static_cast<int64_t>(WEXITSTATUS(_status));
    return -1;  // killed by a signal or never reaped
}

int64_t Process::wait() { return _reap_blocking(); }

void Process::signalNumber(int64_t sig) {
    // F-8: once the child has been waited for, its pid belongs to the kernel again and may
    // be handed to an unrelated process. A signal sent then used to go to whoever had it.
    if (_pid > 0 && !_reaped) ::kill(static_cast<pid_t>(_pid), static_cast<int>(sig));
}
// ADV-§5 Med: terminate()/kill() signal the child's whole process group (the child
// put itself in its own group via setpgid), so grandchildren (a make, a shell and
// its children) are stopped too, not left running. A negative pid targets the group;
// fall back to the single child if the group signal fails (e.g. setpgid didn't take).
void Process::terminate() { if (_pid > 0 && ::kill(static_cast<pid_t>(-_pid), SIGTERM) != 0) signalNumber(SIGTERM); }
void Process::kill()      { if (_pid > 0 && ::kill(static_cast<pid_t>(-_pid), SIGKILL) != 0) signalNumber(SIGKILL); }

// TERM-8: execute() on a terminal child — read the master to EOF (the child exits and the slave
// closes, so the master reports EIO/EOF), collecting all terminal output into the result's stdout.
ProcessResult Process::_runToCompletionPty(::std::shared_ptr<Process> p) {
    ::std::vector<uint8_t> acc;
    uint8_t buf[4096];
    while (p->_pty_master >= 0) {
        int r = ::Yeet::Core::rt::yeet_blocking_wait(p->_pty_master, POLLIN, -1);
        if (r < 0) break;
        ssize_t n = ::read(p->_pty_master, buf, sizeof(buf));
        if (n > 0) { acc.insert(acc.end(), buf, buf + n); continue; }
        break;   // EOF, or EIO after the child exited
    }
    if (p->_pty_master >= 0) { ::close(p->_pty_master); p->_pty_master = -1; }
    ProcessResult r;
    r._stdout = ::Yeet::Core::Bytes(reinterpret_cast<const char*>(acc.data()), acc.size());
    r._exitCode = p->_reap_blocking();
    if (WIFSIGNALED(p->_status)) r._termSignal = static_cast<int64_t>(WTERMSIG(p->_status));
    return r;
}

ProcessResult Process::_runToCompletion(::std::shared_ptr<Process> p, const ::Yeet::Core::Bytes* input) {
    // ADV-§5 High: the old code wrote the ENTIRE stdin before draining stdout/stderr.
    // With a filter whose input exceeds the pipe buffer (~64 KiB), the child blocks
    // writing output (its stdout pipe full) while we block writing its stdin — a
    // deadlock. Feed stdin non-blocking from the SAME poll loop that drains the
    // output pipes, so neither side can wedge the other.
    const uint8_t* in_data = (input ? input->_buf.data() : nullptr);
    size_t in_remaining    = (input ? input->_buf.size() : 0);
    if (p->_stdin_fd >= 0) {
        if (in_remaining == 0) {
            p->closeStdin();   // no input: EOF the child's stdin immediately
        } else {
            int fl = ::fcntl(p->_stdin_fd, F_GETFL, 0);
            if (fl >= 0) ::fcntl(p->_stdin_fd, F_SETFL, fl | O_NONBLOCK);
        }
    }

    ::std::vector<uint8_t> out_acc, err_acc;
    uint8_t buf[4096];
    while (p->_stdout_fd >= 0 || p->_stderr_fd >= 0 || p->_stdin_fd >= 0) {
        struct pollfd fds[3];
        int si = -1, oi = -1, ei = -1, nf = 0;
        if (p->_stdin_fd  >= 0) { fds[nf] = { p->_stdin_fd,  POLLOUT, 0 }; si = nf++; }
        if (p->_stdout_fd >= 0) { fds[nf] = { p->_stdout_fd, POLLIN,  0 }; oi = nf++; }
        if (p->_stderr_fd >= 0) { fds[nf] = { p->_stderr_fd, POLLIN,  0 }; ei = nf++; }
        if (nf == 0) break;
        if (poll(fds, nf, -1) <= 0) break;
        // Feed stdin as the child makes room; EOF it once everything is written.
        if (si >= 0 && (fds[si].revents & (POLLOUT | POLLERR | POLLHUP))) {
            if (fds[si].revents & (POLLERR | POLLHUP)) {
                p->closeStdin();
            } else {
                ssize_t n = ::write(p->_stdin_fd, in_data, in_remaining);
                if (n > 0) { in_data += n; in_remaining -= static_cast<size_t>(n); }
                else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { p->closeStdin(); }
                if (in_remaining == 0 && p->_stdin_fd >= 0) p->closeStdin();
            }
        }
        for (int i = 0; i < 2; ++i) {
            int idx = (i == 0) ? oi : ei;
            int& fd = (i == 0) ? p->_stdout_fd : p->_stderr_fd;
            auto& acc = (i == 0) ? out_acc : err_acc;
            if (idx < 0 || fd < 0) continue;
            if (!(fds[idx].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n > 0) acc.insert(acc.end(), buf, buf + n);
            else { ::close(fd); fd = -1; }
        }
    }
    p->closeStdin();   // ensure the child sees EOF even if the loop exited early

    ProcessResult r;
    r._stdout = out_acc.empty() ? ::Yeet::Core::Bytes()
              : ::Yeet::Core::Bytes(reinterpret_cast<const char*>(out_acc.data()), out_acc.size());
    r._stderr = err_acc.empty() ? ::Yeet::Core::Bytes()
              : ::Yeet::Core::Bytes(reinterpret_cast<const char*>(err_acc.data()), err_acc.size());
    p->_reap_blocking();
    r._exitCode   = WIFEXITED(p->_status)   ? static_cast<int64_t>(WEXITSTATUS(p->_status)) : -1;
    r._termSignal = WIFSIGNALED(p->_status) ? static_cast<int64_t>(WTERMSIG(p->_status))    : 0;
    return r;
}

ProcessResult Process::run(const ::std::vector<::std::string>& argv) {
    auto p = _captured(argv, nullptr); p->_launch(); return _runToCompletion(p, nullptr);
}
ProcessResult Process::runInput(const ::std::vector<::std::string>& argv, const ::Yeet::Core::Bytes& input) {
    auto p = _captured(argv, nullptr); p->_launch(); return _runToCompletion(p, &input);
}
ProcessResult Process::runInDir(const ::std::vector<::std::string>& argv, const ::std::string& dir) {
    auto p = _captured(argv, &dir); p->_launch(); return _runToCompletion(p, nullptr);
}

// ---- PROC-2: signals ----

bool Signal::sendTo(int64_t pid, int64_t sig) {
    return ::kill(static_cast<pid_t>(pid), static_cast<int>(sig)) == 0;
}

int64_t Signal::waitForAny(const ::std::vector<int64_t>& sigs) {
    if (sigs.empty()) return -1;
    sigset_t set;
    sigemptyset(&set);
    for (int64_t s : sigs) sigaddset(&set, static_cast<int>(s));
    // Block the signals so sigwait dequeues them instead of their default
    // dispositions running.
    ::sigprocmask(SIG_BLOCK, &set, nullptr);
    int got = 0;
    if (::sigwait(&set, &got) != 0) return -1;
    return static_cast<int64_t>(got);
}

int64_t Signal::waitFor(int64_t sig) {
    return waitForAny(::std::vector<int64_t>{sig});
}

// ============================================================================
// PROC-3: process & system introspection
// ============================================================================
int64_t System::pid()        { return (int64_t)::getpid(); }
int64_t System::parentPid()  { return (int64_t)::getppid(); }
int64_t System::cpuCount()   { long n = ::sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int64_t)n : 1; }

int64_t System::totalMemory() {
    struct sysinfo si; if (::sysinfo(&si) != 0) return 0;
    return (int64_t)si.totalram * (int64_t)si.mem_unit;
}
int64_t System::freeMemory() {
    struct sysinfo si; if (::sysinfo(&si) != 0) return 0;
    return (int64_t)si.freeram * (int64_t)si.mem_unit;
}
int64_t System::uptimeSeconds() {
    struct sysinfo si; if (::sysinfo(&si) != 0) return 0;
    return (int64_t)si.uptime;
}
double System::loadAverage1m() {
    double la[3];
    if (::getloadavg(la, 3) < 1) return 0.0;
    return la[0];
}
int64_t System::userId()  { return (int64_t)::getuid(); }
int64_t System::groupId() { return (int64_t)::getgid(); }
bool    System::isRoot()  { return ::geteuid() == 0; }

::std::string System::userName() {
    struct passwd* pw = ::getpwuid(::getuid());
    return (pw && pw->pw_name) ? ::std::string(pw->pw_name) : ::std::string();
}
::std::string System::hostName() {
    char buf[256];
    if (::gethostname(buf, sizeof(buf)) != 0) return "";
    buf[sizeof(buf) - 1] = '\0';
    return ::std::string(buf);
}

// PROC-5 (kavik #2): this machine's IPv4 interface addresses, via getifaddrs.
// One record per IPv4 address (an interface with aliases appears once each);
// loopback included so the caller decides. Empty on getifaddrs failure — a
// machine whose interfaces cannot be read is one with nothing to report, not
// an exception a caller must plan for.
::std::vector<::std::shared_ptr<InterfaceAddress>> System::localAddresses() {
    ::std::vector<::std::shared_ptr<InterfaceAddress>> out;
    struct ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return out;
    for (struct ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET) continue;
        auto rec = ::std::make_shared<InterfaceAddress>();
        rec->_name = a->ifa_name ? a->ifa_name : "";
        char buf[INET_ADDRSTRLEN] = {0};
        const auto* sin = reinterpret_cast<const struct sockaddr_in*>(a->ifa_addr);
        if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) rec->_ipv4 = buf;
        if (a->ifa_netmask && a->ifa_netmask->sa_family == AF_INET) {
            const auto* nm = reinterpret_cast<const struct sockaddr_in*>(a->ifa_netmask);
            char nbuf[INET_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET, &nm->sin_addr, nbuf, sizeof(nbuf))) rec->_netmask = nbuf;
        }
        rec->_isLoopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        rec->_isUp       = (a->ifa_flags & IFF_UP) != 0;
        out.push_back(rec);
    }
    ::freeifaddrs(list);
    return out;
}

::std::vector<::std::string> System::processIds() {
    ::std::vector<::std::string> out;
    DIR* d = ::opendir("/proc");
    if (!d) return out;
    struct dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        const char* n = e->d_name;
        bool numeric = *n != '\0';
        for (const char* p = n; *p; ++p) if (*p < '0' || *p > '9') { numeric = false; break; }
        if (numeric) out.push_back(n);
    }
    ::closedir(d);
    return out;
}
::std::string System::processName(int64_t pid) {
    ::std::string path = "/proc/" + ::std::to_string(pid) + "/comm";
    FILE* f = ::Yeet::Core::yeet_fopen(path.c_str(), "r");
    if (!f) return "";
    char buf[256]; ::std::string name;
    if (::fgets(buf, sizeof(buf), f)) name = buf;
    ::fclose(f);
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
    return name;
}

// ============================================================================
// FS-6: filesystem watching (inotify)
// ============================================================================
// Null-safety follow-up 5: a watch that cannot be set up throws (the path and OS
// reason) rather than returning nil; the result is NonNull<FileWatcher>.
::Yeet::Core::NonNull<FileWatcher> FileWatcher::watch(const ::std::string& path) {
    detail::require_path(path, "FileWatcher.watch");
    int fd = ::inotify_init1(IN_CLOEXEC);
    if (fd < 0) throw ::Yeet::Core::FilesystemException(path, ::std::string("FileWatcher.watch: inotify_init1 failed: ") + ::std::strerror(errno));
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO
                  | IN_DELETE_SELF | IN_MOVE_SELF;
    int wd = ::inotify_add_watch(fd, path.c_str(), mask);
    if (wd < 0) { int e = errno; ::close(fd); throw ::Yeet::Core::FilesystemException(path, ::std::string("FileWatcher.watch: cannot watch: ") + ::std::strerror(e)); }
    auto w = ::std::make_shared<FileWatcher>();
    w->_fd = fd; w->_wd = wd;
    return w;
}

// Wait until `fd` is readable, at most timeout_ms. >0 readable, 0 timed out, <0 error.
// EINTR restarts with the time that is left.
static int _poll_readable(int fd, int64_t timeout_ms) {
    auto deadline = ::Yeet::Core::rt::yeet_deadline_after_ms(timeout_ms);   //  (B-9): a huge timeout overflowed into "already expired"
    for (;;) {
        auto left = ::std::chrono::duration_cast<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
        if (left < 0) left = 0;
        if (left > 0x7fffffff) left = 0x7fffffff;
        struct pollfd p{fd, POLLIN, 0};
        int r = ::poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

bool FileWatcher::_fill(int64_t timeoutMs) {
    if (_fd < 0) return false;
    if (timeoutMs >= 0) {
        // poll, not select:
        // an fd_set holds descriptors 0..1023, and FD_SET on a higher one aborts the
        // process — a watcher created in a program with a thousand files open.
        if (_poll_readable(_fd, timeoutMs) <= 0) return false;                    // timeout/error
    }
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n = ::read(_fd, buf, sizeof(buf));
    if (n <= 0) return false;
    for (char* p = buf; p < buf + n; ) {
        auto* ev = reinterpret_cast<struct inotify_event*>(p);
        auto we = ::std::make_shared<WatchEvent>();
        we->_name = (ev->len > 0) ? ::std::string(ev->name) : ::std::string();
        we->_isDir = (ev->mask & IN_ISDIR) != 0;
        // the kernel dropped events because they were not read fast enough: say so, rather
        // than report an unnamed "other"
        if (ev->mask & IN_Q_OVERFLOW)                      we->_kind = "overflow";
        else if (ev->mask & IN_CREATE)                     we->_kind = "created";
        else if (ev->mask & (IN_DELETE | IN_DELETE_SELF))  we->_kind = "deleted";
        else if (ev->mask & (IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF)) we->_kind = "moved";
        else if (ev->mask & IN_MODIFY)                     we->_kind = "modified";
        else                                               we->_kind = "other";
        _queue.push_back(we);
        p += sizeof(struct inotify_event) + ev->len;
    }
    return !_queue.empty();
}

WatchEventPtr FileWatcher::next() {
    while (_queue.empty()) if (!_fill(-1)) return nullptr;
    auto e = _queue.front(); _queue.erase(_queue.begin());
    return e;
}
WatchEventPtr FileWatcher::nextTimeoutMs(int64_t ms) {
    if (_queue.empty() && !_fill(ms)) return nullptr;
    if (_queue.empty()) return nullptr;
    auto e = _queue.front(); _queue.erase(_queue.begin());
    return e;
}
void FileWatcher::close() {
    if (_fd >= 0) { ::close(_fd); _fd = -1; _wd = -1; }
}

// ============================================================================
// AF_UNIX (Unix domain) stream sockets — NET-3
// ============================================================================
namespace {
// Fill `addr` for a filesystem or abstract AF_UNIX address. Returns the
// socklen_t to pass to bind/connect, or 0 if the name is too long.
socklen_t fill_un_(struct sockaddr_un& addr, const ::std::string& name, bool abstract) {
    ::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (name.size() + 1 > sizeof(addr.sun_path)) return 0;
    if (abstract) {
        addr.sun_path[0] = '\0';                              // leading NUL = abstract
        ::memcpy(addr.sun_path + 1, name.data(), name.size());
        return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + name.size());
    }
    ::memcpy(addr.sun_path, name.data(), name.size());        // NUL-terminated via memset
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + name.size() + 1);
}
}  // namespace

// Null-safety follow-up 5: the UnixSocket producers throw UnixSocketException (naming
// the address and OS reason) and return NonNull<UnixSocket>; a failure is never a nil.
// acceptTimeoutMs keeps nil for "nothing arrived in time" (an honest absence).
namespace {
[[noreturn]] void un_fail_(int fd, const ::std::string& what, const ::std::string& name, socklen_t len) {
    int e = errno;
    if (fd >= 0) ::close(fd);
    if (len == 0) throw UnixSocketException(what + ": address too long: " + name);
    throw UnixSocketException(what + " " + name + ": " + ::std::strerror(e));
}
}  // namespace

::Yeet::Core::NonNull<UnixSocket> UnixSocket::connectPath(const ::std::string& path) {
    if (path.find('\0') != ::std::string::npos) throw UnixSocketException("UnixSocket.connectPath: the path contains a NUL character");
    int fd = ::Yeet::Core::yeet_socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) un_fail_(-1, "UnixSocket.connectPath: socket() failed for", path, 1);
    struct sockaddr_un addr; socklen_t len = fill_un_(addr, path, false);
    if (len == 0 || ::connect(fd, (struct sockaddr*)&addr, len) < 0) un_fail_(fd, "UnixSocket.connectPath: cannot connect to", path, len);
    auto s = ::std::make_shared<UnixSocket>(); s->_fd = fd; s->_connected = true; return s;
}
::Yeet::Core::NonNull<UnixSocket> UnixSocket::connectAbstract(const ::std::string& name) {
    int fd = ::Yeet::Core::yeet_socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) un_fail_(-1, "UnixSocket.connectAbstract: socket() failed for", name, 1);
    struct sockaddr_un addr; socklen_t len = fill_un_(addr, name, true);
    if (len == 0 || ::connect(fd, (struct sockaddr*)&addr, len) < 0) un_fail_(fd, "UnixSocket.connectAbstract: cannot connect to @", name, len);
    auto s = ::std::make_shared<UnixSocket>(); s->_fd = fd; s->_connected = true; return s;
}
::Yeet::Core::NonNull<UnixSocket> UnixSocket::listenOnPath(const ::std::string& path) {
    if (path.find('\0') != ::std::string::npos) throw UnixSocketException("UnixSocket.listenOnPath: the path contains a NUL character");
    int fd = ::Yeet::Core::yeet_socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) un_fail_(-1, "UnixSocket.listenOnPath: socket() failed for", path, 1);
    // Second -12-06 (G-4): clear a stale SOCKET file — and only that. This used to
    // unlink whatever was at the path: listening on a path that held a regular file deleted
    // the file.
    {
        struct stat st;
        if (::lstat(path.c_str(), &st) == 0) {
            if (!S_ISSOCK(st.st_mode)) { ::close(fd); throw UnixSocketException("UnixSocket.listenOnPath: " + path + " exists and is not a socket; it was left alone"); }
            ::unlink(path.c_str());
        }
    }
    struct sockaddr_un addr; socklen_t len = fill_un_(addr, path, false);
    if (len == 0 || ::bind(fd, (struct sockaddr*)&addr, len) < 0) un_fail_(fd, "UnixSocket.listenOnPath: cannot bind", path, len);
    if (::listen(fd, 16) < 0) un_fail_(fd, "UnixSocket.listenOnPath: listen() failed on", path, 1);
    auto s = ::std::make_shared<UnixSocket>(); s->_fd = fd; s->_connected = true; return s;
}
::Yeet::Core::NonNull<UnixSocket> UnixSocket::listenOnAbstract(const ::std::string& name) {
    int fd = ::Yeet::Core::yeet_socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) un_fail_(-1, "UnixSocket.listenOnAbstract: socket() failed for", name, 1);
    struct sockaddr_un addr; socklen_t len = fill_un_(addr, name, true);
    if (len == 0 || ::bind(fd, (struct sockaddr*)&addr, len) < 0) un_fail_(fd, "UnixSocket.listenOnAbstract: cannot bind @", name, len);
    if (::listen(fd, 16) < 0) un_fail_(fd, "UnixSocket.listenOnAbstract: listen() failed on @", name, 1);
    auto s = ::std::make_shared<UnixSocket>(); s->_fd = fd; s->_connected = true; return s;
}

::Yeet::Core::NonNull<UnixSocket> UnixSocket::accept() {
    int cfd = ::Yeet::Core::yeet_accept(_fd, nullptr, nullptr);
    if (cfd < 0) throw UnixSocketException(::std::string("UnixSocket.accept: ") + (_fd < 0 ? "the listener is closed" : ::std::strerror(errno)));
    auto s = ::std::make_shared<UnixSocket>(); s->_fd = cfd; s->_connected = true; return s;
}
::std::shared_ptr<UnixSocket> UnixSocket::acceptTimeoutMs(int64_t timeout_ms) {
    if (_fd < 0) throw UnixSocketException("UnixSocket.acceptTimeoutMs: the listener is closed");
    if (_poll_readable(_fd, timeout_ms) <= 0) return nullptr;   // nothing arrived in time: an honest nil (poll, not select)
    return accept().shared();
}

void UnixSocket::setReadTimeoutMs(int64_t ms) {
    if (ms < 0) throw UnixSocketException("UnixSocket.setReadTimeoutMs: " + ::std::to_string(ms) + " is negative (0 means no limit)");
    _read_timeout_ms = ms;
}

// Wait for the socket to become readable under the read timeout (none set: return at
// once and let the read block). The limit applies to each wait for the peer — a peer
// that keeps sending is never timed out, one that goes quiet is.
static void _unix_await_readable(int fd, int64_t timeout_ms, const char* what) {
    if (timeout_ms <= 0) return;
    int r = _poll_readable(fd, timeout_ms);
    if (r == 0)
        throw UnixSocketException(::std::string("UnixSocket.") + what + ": nothing arrived in " + ::std::to_string(timeout_ms) + " ms (read timeout)");
    if (r < 0)
        throw UnixSocketException(::std::string("UnixSocket.") + what + ": " + ::std::strerror(errno));
}

::Yeet::Core::Bytes UnixSocket::readBytes(int64_t n) {
    // ADV-§5 Low: a negative count cast to size_t became an enormous allocation.
    if (n < 0) throw UnixSocketException("UnixSocket.readBytes: negative count");
    if (n == 0) return ::Yeet::Core::Bytes(0);
    // Second -12-06 (G-5): the buffer grows as bytes arrive. It used to be
    // allocated at the full count first — a count usually read from the peer (a length
    // prefix), so a peer could ask this process for 16 GiB by sending 8 bytes.
    ::std::vector<uint8_t> buf;
    int64_t total = 0;
    while (total < n) {
        const size_t want = static_cast<size_t>(::std::min<int64_t>(n - total, 1 << 20));
        buf.resize(static_cast<size_t>(total) + want);
        _unix_await_readable(_fd, _read_timeout_ms, "readBytes");
        ssize_t r = ::recv(_fd, buf.data() + total, want, 0);
        if (r < 0 && errno == EINTR) continue;        // a signal is not a closed connection
        if (r <= 0) { _connected = false; throw UnixSocketException("UnixSocket: connection closed during read"); }
        total += r;
    }
    buf.resize(static_cast<size_t>(total));
    ::Yeet::Core::Bytes b(0);
    b._buf.assign(buf.begin(), buf.end());
    return b;
}

#ifndef YEET_OS_UNIXSOCKET_MAX_LINE_BYTES
#define YEET_OS_UNIXSOCKET_MAX_LINE_BYTES (1024 * 1024)
#endif
::std::string UnixSocket::readLine() {
    ::std::string line; char ch;
    while (true) {
        _unix_await_readable(_fd, _read_timeout_ms, "readLine");
        ssize_t r = ::recv(_fd, &ch, 1, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { _connected = false; break; }
        if (ch == '\n') break;
        if (ch != '\r') line += ch;
        // G-5: a peer that never sends a newline could grow this without limit. The same
        // 1 MiB bound as Yeet.Net.Sockets' readLine.
        if (line.size() > YEET_OS_UNIXSOCKET_MAX_LINE_BYTES)
            throw UnixSocketException("UnixSocket.readLine: line longer than " + ::std::to_string(YEET_OS_UNIXSOCKET_MAX_LINE_BYTES) + " bytes");
    }
    return line;
}

void UnixSocket::writeBytes(const ::Yeet::Core::Bytes& b) {
    size_t total = 0;
    while (total < b._buf.size()) {
        ssize_t r = ::send(_fd, b._buf.data() + total, b._buf.size() - total, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { _connected = false; throw UnixSocketException(::std::string("UnixSocket: write failed: ") + ::std::strerror(errno)); }
        total += (size_t)r;
    }
}
void UnixSocket::writeString(const ::std::string& s) {
    size_t total = 0;
    while (total < s.size()) {
        ssize_t r = ::send(_fd, s.data() + total, s.size() - total, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { _connected = false; throw UnixSocketException(::std::string("UnixSocket: write failed: ") + ::std::strerror(errno)); }
        total += (size_t)r;
    }
}

void UnixSocket::sendFd(int64_t fd) {
    if (yeet_uds_send_fd_(_fd, (int)fd) < 0)
        throw UnixSocketException("UnixSocket.sendFd: sendmsg failed");
}
int64_t UnixSocket::receiveFd() {
    _unix_await_readable(_fd, _read_timeout_ms, "receiveFd");
    return yeet_uds_recv_fd_(_fd);
}

void UnixSocket::close() {
    if (_fd >= 0) { ::close(_fd); _fd = -1; _connected = false; }
}

}  // namespace Yeet::Foundation::OS
