// yeet_foundation_os.h — Yeet Standard Library: Yeet.Foundation.OS
// Yeet usage: import Yeet.Foundation.OS: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.OS. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include "yeet_foundation_eventloop.h"   // A.4: OS depends on EventLoop (after:do: schedules on it);
                                         // a module header brings in its deps' headers (as timer.h/sockets.h do)

// System headers — included at global scope, never inside a namespace.
#include <fstream>
#include <filesystem>
#include <deque>
#include <thread>
#include <chrono>
#include <functional>
#include <cstdio>
#include <sys/wait.h>
#include <sys/socket.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef __linux__
#include <unistd.h>
#endif

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9). No-ops in a normal
// build; [[clang::annotate]] under -DYEET_GENERATING. /// above a marked member is its doc.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). No YEET_NULLABLE here any more:
// bare IS the nullable signal. File open*, FileLock lock*, Process start*, FileWatcher watch,
// UnixSocket connect*/listen*/accept throw on failure (NonNull); the honest absences are bare —
// FileLock tryLock* (contended), FileWatcher next* (closed / nothing in time), acceptTimeoutMs:.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP         [[clang::annotate("yeet:prop")]]
  #define YEET_LANE_CLOSURE(n, lane)  [[clang::annotate("yeet:closure_lane=" #n ":" #lane)]]
  // Closures as objects: who `self` is inside closure slot n. OWNER(n, Invocation) is a built
  // owner; OWNER_PENDING(n, T) declares the owner a later phase gives it (T1 requires one of them).
  #define YEET_CLOSURE_OWNER(n, owner)          [[clang::annotate("yeet:closure_owner=" #n ":" #owner)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
  #define YEET_LANE_CLOSURE(n, lane)
  #define YEET_CLOSURE_OWNER(n, owner)
#endif

namespace Yeet::Foundation::OS {

// ---- Module: IO ----

// ── FS-3: file metadata (stat/lstat) ──────────────────────────────────────
// Value object returned by [File stat:path] / [File lstat:path]. Passed by
// value (no shared_ptr) like the other small stdlib value types. Times are
// whole seconds since the Unix epoch; mode() is the low permission/special
// bits (e.g. 0644). isSymlink() is only ever true via lstat: — stat: follows
// symlinks and reports the target.
// Two rules every path in this module now follows.
//
// F-2 — a path with a NUL in it is refused. The kernel reads a path as a C string, so
// "notes.txt\0.png" opened notes.txt, and everything after the NUL — a required
// extension, a suffix the program appended — was dropped without a word. Worse, the text
// checks in this module looked at the whole string while the kernel looked at the part
// before the NUL: [Path root:… contains:"link\0"] did not see that `link` is a symlink
// leaving the root, and answered true.
//
// F-1 — std::filesystem reports failures by throwing std::filesystem::filesystem_error,
// which is not a Yeet exception: catch:(FilesystemException) does not see it. A question
// (exists:, isFile:, isDirectory:) now answers false when the path cannot be examined —
// a symlink loop, a name too long, a directory that may not be searched — and an action
// raises FilesystemException.
namespace detail {
inline bool path_ok(const ::std::string& p) { return p.find('\0') == ::std::string::npos; }
inline ::std::string path_shown(const ::std::string& p) {
    ::std::string o; for (char ch : p.substr(0, 300)) o += (ch == '\0') ? ::std::string("\\0") : ::std::string(1, ch); return o;
}
inline void require_path(const ::std::string& p, const char* what) {
    if (!path_ok(p)) throw ::Yeet::Core::FilesystemException(path_shown(p), ::std::string(what) + ": the path contains a NUL character");
}
[[noreturn]] inline void fs_fail(const ::std::string& p, const char* what, const ::std::error_code& ec) {
    throw ::Yeet::Core::FilesystemException(path_shown(p), ::std::string(what) + ": " + ec.message());
}
}  // namespace detail

struct FileInfo {
    int64_t _size = 0;
    int64_t _mtime = 0, _atime = 0, _ctime = 0;
    int64_t _mode = 0, _uid = 0, _gid = 0, _inode = 0;
    bool _isFile = false, _isDir = false, _isSymlink = false;

    /// The file size in bytes.
    YEET_API int64_t size() const { return _size; }
    /// Last-modified time, in whole seconds since the Unix epoch.
    YEET_API int64_t modifiedTime() const { return _mtime; }
    /// Last-access time, in whole seconds since the Unix epoch.
    YEET_API int64_t accessedTime() const { return _atime; }
    /// Last status-change time, in whole seconds since the Unix epoch.
    YEET_API int64_t changedTime() const { return _ctime; }
    /// The low permission and special-mode bits (e.g. 0o644).
    YEET_API int64_t mode() const { return _mode; }
    /// The owning user's numeric id.
    YEET_API int64_t uid() const { return _uid; }
    /// The owning group's numeric id.
    YEET_API int64_t gid() const { return _gid; }
    /// The inode number.
    YEET_API int64_t inode() const { return _inode; }
    /// True when the path is a regular file.
    YEET_API bool isFile() const { return _isFile; }
    /// True when the path is a directory.
    YEET_API bool isDirectory() const { return _isDir; }
    /// True when the path is a symbolic link (only ever true from lstat:).
    YEET_API bool isSymlink() const { return _isSymlink; }
};

/// @lane handle
class File : public ::Yeet::Core::rt::Homed {
public:
    ::std::fstream _stream;
    ::std::string _path;
    bool _is_open = false;

    File() {}

    // readAll — read entire file as string
    /// Reads the entire file at a path and returns its contents as a string.
    YEET_API static ::std::string readAll(const ::std::string& path);

    /// True when a file or directory exists at the path.
    YEET_API static bool exists(const ::std::string& path) { ::std::error_code ec; return detail::path_ok(path) && ::std::filesystem::exists(path, ec) && !ec; }

    /// The file's last-modified time, in whole seconds since the Unix epoch.
    YEET_API static int64_t modifiedTime(const ::std::string& path);

    /// Deletes the file at the path.
    YEET_API_AS("delete:") static void delete_file(const ::std::string& path);

    /// Creates the directory at the path, including any missing parents.
    YEET_API static void createDirectory(const ::std::string& path) {
        detail::require_path(path, "createDirectory");
        ::std::error_code ec; ::std::filesystem::create_directories(path, ec);
        if (ec) detail::fs_fail(path, "Cannot create directory", ec);
    }

    // Path manipulation — always available
    /// The parent-directory part of a path ("." when there is none).
    YEET_API static ::std::string dirname(const ::std::string& p) { auto r = ::std::filesystem::path(p).parent_path().string(); return r.empty() ? "." : r; }
    /// The final component of a path.
    YEET_API static ::std::string basename(const ::std::string& p) { return ::std::filesystem::path(p).filename().string(); }
    /// The file extension of a path, including the leading dot.
    YEET_API static ::std::string extension(const ::std::string& p) { return ::std::filesystem::path(p).extension().string(); }
    /// The final path component without its extension.
    YEET_API static ::std::string stem(const ::std::string& p) { return ::std::filesystem::path(p).stem().string(); }

    // write:toFile: — write text to a file, creating or overwriting
    /// Writes text to a file, creating or overwriting it.
    YEET_API_AS("write:toFile:") static void write_toFile(const ::std::string& text, const ::std::string& path);

    /// The names of the entries in a directory.
    YEET_API static ::std::vector<::std::string> list(const ::std::string& path);

    /// Opens a file for reading; throws FileNotFoundException if it cannot be opened.
    YEET_API static ::Yeet::Core::NonNull<File> open(const ::std::string& path);

    /// Opens a file for writing, creating or truncating it. Throws FilesystemException if it cannot be opened.
    YEET_API static ::Yeet::Core::NonNull<File> openForWriting(const ::std::string& path);

    /// Opens a file for appending, creating it if needed; throws FilesystemException if it cannot be opened.
    YEET_API static ::Yeet::Core::NonNull<File> openForAppending(const ::std::string& path);

    ::std::string readAll_inst() { return ::std::string((::std::istreambuf_iterator<char>(_stream)), ::std::istreambuf_iterator<char>()); }

    /// Reads the next line, or nil at end of file.
    YEET_API ::std::optional<::std::string> readLine();

    /// Reads all remaining lines.
    YEET_API ::std::vector<::std::string> readLines();

    // write/writeLine flush after every call so the data is durable as soon as
    // the call returns — a same-run reader (including the static readAll, which
    // opens its own stream) sees it without needing close() first. The buffered
    // alternative is a footgun: it "works across runs, fails within a run".
    // these four never looked at the stream afterwards. A handle
    // from open: (read-only), a full disk, an I/O error: the call returned normally and
    // the text was gone. (writeBytes: already checked.)
    void _wrote(const char* what) {
        if (_stream.fail()) {
            _stream.clear();
            throw ::Yeet::Core::FilesystemException(_path, ::std::string(what) + ": the text was not written (is the file open for writing? is the disk full?)");
        }
    }
    void write(const ::std::string& content) { _stream << content; _stream.flush(); _wrote("write"); }
    void writeLine(const ::std::string& content) { _stream << content << '\n'; _stream.flush(); _wrote("writeLine"); }
    // Text append — mirror of write/writeLine that positions at end-of-file
    // first, so it appends regardless of how the handle was opened (the String
    // analogue of appendBytes:). Flushes for the same durability reason.
    void append(const ::std::string& content) { _stream.seekp(0, ::std::ios::end); _stream << content; _stream.flush(); _wrote("append"); }
    void appendLine(const ::std::string& content) { _stream.seekp(0, ::std::ios::end); _stream << content << '\n'; _stream.flush(); _wrote("appendLine"); }
    void close() { _stream.close(); _is_open = false; }
    /// True while the file handle is open.
    YEET_API bool isOpen() const { return _is_open; }

    // ── FS-1: binary surface ─────────────────────────────────────────────
    // readAllBytes  — current offset to EOF. Empty Bytes on empty/at-EOF.
    // readBytes:n   — up to n bytes; fewer at EOF; empty Bytes at EOF. n<0 throws.
    // writeBytes:b  — writes all of b at the current position.
    // appendBytes:b — writes all of b at end-of-file.
    // EOF is not an error; real I/O failures throw FilesystemException
    // (the same type the String write path uses).
    /// Reads from the current offset to end of file as a Bytes.
    YEET_API ::Yeet::Core::Bytes readAllBytes();
    /// Reads up to n bytes from the current offset (fewer at end of file); a negative n raises.
    YEET_API ::Yeet::Core::Bytes readBytes(int64_t n);
    void writeBytes(const ::Yeet::Core::Bytes& b);
    void appendBytes(const ::Yeet::Core::Bytes& b);

    // ── FS-2: random access ───────────────────────────────────────────────
    // seek:        absolute byte offset from the start of the file (SEEK_SET).
    // seek:whence: offset relative to whence — 0=start, 1=current, 2=end.
    //              A positive offset from end (whence 2) seeks past EOF; the
    //              next write zero-fills the gap (standard lseek behaviour).
    // tell:        current byte offset from the start, or -1 if unavailable.
    // truncate:    set the file length in bytes — shrinks (discarding the tail)
    //              or grows with zero-fill. Does not move the offset.
    // Real I/O failures throw FilesystemException (same type as the rest of File).
    /// Moves the read/write offset to an absolute byte position from the start.
    YEET_API void seek(int64_t offset);
    /// Moves the offset relative to whence (0 start, 1 current, 2 end).
    YEET_API_AS("seek:whence:") void seek_whence(int64_t offset, int64_t whence);
    /// The current byte offset from the start, or -1 if unavailable.
    YEET_API int64_t tell();
    /// Sets the file length in bytes, shrinking it or growing it with zero-fill; the offset is unchanged.
    YEET_API void truncate(int64_t length);

    // ── FS-3: metadata ────────────────────────────────────────────────────
    // stat: follows symlinks; lstat: reports the link itself. Both throw
    // FilesystemException if the path can't be stat'd (e.g. it doesn't exist).
    /// Metadata for a path, following symbolic links; raises if it cannot be read.
    YEET_API static FileInfo stat(const ::std::string& path);
    /// Metadata for a path without following a symbolic link; raises if it cannot be read.
    YEET_API static FileInfo lstat(const ::std::string& path);

    // ── FS-4: permissions, ownership, symlinks ────────────────────────────
    // setMode:        chmod — low 12 mode bits (e.g. 0o644 == 420). Throws on failure.
    // setOwner:       chown — uid/gid; pass -1 for either to leave it unchanged.
    // createSymlink:  symlink(target -> linkPath); target may be relative.
    // readSymlink:    the unresolved target stored in a symlink.
    // createHardlink: link(target -> linkPath); both must be on one filesystem.
    // All throw FilesystemException on failure.
    /// Sets a path's permission bits (the low 12 mode bits); raises on failure.
    YEET_API_AS("chmod:to:") static void setMode(const ::std::string& path, int64_t mode);
    /// Sets a path's owner uid and group gid; pass -1 for either to leave it unchanged.
    YEET_API_AS("chown:uid:gid:") static void setOwner(const ::std::string& path, int64_t uid, int64_t gid);
    /// Creates a symbolic link at a path pointing to a target.
    YEET_API_AS("createSymlink:at:") static void createSymlink(const ::std::string& target, const ::std::string& linkPath);
    /// The unresolved target stored in a symbolic link.
    YEET_API_AS("readlink:") static ::std::string readSymlink(const ::std::string& path);
    /// Creates a hard link at a path to a target on the same filesystem.
    YEET_API_AS("createHardlink:at:") static void createHardlink(const ::std::string& target, const ::std::string& linkPath);

    // ── FS-7: durable + atomic writes, temp files ─────────────────────────
    // makeTemp/makeTempDir: create a uniquely-named temp file (0600) / dir
    //   (0700) under $TMPDIR (or /tmp) and return its path; left in place for
    //   the caller to use.
    // fsyncPath: flush a file's (or directory's) data to disk by path — pair it
    //   after a write to make that write durable across a crash / power loss.
    //   Works on fstream-written files because write/writeLine flush to the
    //   kernel first; fsync then forces the kernel's pages out to the device.
    // write:toFileAtomically: / writeBytes:toFileAtomically: — crash-safe
    //   replace: write to a temp file in the target's directory, fsync it, then
    //   atomically rename over the target and fsync the directory. A reader ever
    //   sees the complete old or complete new contents, never a half-written
    //   mix. All throw FilesystemException on failure.
    /// Creates a uniquely-named temporary file (mode 0600) and returns its path.
    YEET_API static ::std::string makeTemp();
    /// Creates a uniquely-named temporary directory (mode 0700) and returns its path.
    YEET_API static ::std::string makeTempDir();
    /// Flushes a file or directory at a path to disk, making prior writes durable.
    YEET_API static void fsyncPath(const ::std::string& path);
    /// Writes text to a file crash-safely: a reader ever sees the complete old or complete new contents, never a mix.
    YEET_API_AS("write:toFileAtomically:") static void write_toFileAtomically(const ::std::string& text, const ::std::string& path);
    /// Writes bytes to a file crash-safely: a reader ever sees the complete old or complete new contents, never a mix.
    YEET_API_AS("writeBytes:toFileAtomically:") static void writeBytes_toFileAtomically(const ::Yeet::Core::Bytes& bytes, const ::std::string& path);
};

// ── FS-5: advisory file locking (flock) ───────────────────────────────────────
// A whole-file advisory lock held on a dedicated lock file. The lock is owned by
// an open file descriptor and released by release() or when the FileLock is
// destroyed. Acquisition opens (creating if needed) the lock path.
//   [FileLock lockExclusive:path] / lockShared:     — blocking; returns a held
//                                                      lock, or throws.
//   [FileLock tryLockExclusive:path] / tryLockShared:
//                                                    — non-blocking; returns the
//                                                      lock, or nil if contended.
/// @lane handle
class FileLock : public ::Yeet::Core::rt::Homed {
public:
    int _fd = -1;
    ::std::string _path;
    bool _held = false;

    FileLock() {}
    ~FileLock() { release(); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    /// Acquires a blocking whole-file exclusive lock on the lock file at a path; returns the held lock or raises.
    /// @blocking
    YEET_API static ::Yeet::Core::NonNull<FileLock> lockExclusive(const ::std::string& path);
    /// Acquires a blocking whole-file shared lock on the lock file at a path; returns the held lock or raises.
    /// @blocking
    YEET_API static ::Yeet::Core::NonNull<FileLock> lockShared(const ::std::string& path);
    /// Tries to take an exclusive lock without blocking; returns the held lock, or nil if it is contended.
    YEET_API static ::std::shared_ptr<FileLock> tryLockExclusive(const ::std::string& path);
    /// Tries to take a shared lock without blocking; returns the held lock, or nil if it is contended.
    YEET_API static ::std::shared_ptr<FileLock> tryLockShared(const ::std::string& path);

    /// Releases the lock (also released when the FileLock is destroyed).
    YEET_API void release();
    /// True while the lock is held.
    YEET_API bool isHeld() const { return _held; }
    ::std::string get_path() const { return _path; }
};

class Args {
    ::std::vector<::std::string> _positionals;
    ::std::unordered_map<::std::string, ::std::string> _options;
    ::std::unordered_set<::std::string> _flags;
    ::std::vector<::std::string> _raw;
    void _parse_from(const ::std::vector<::std::string>& argv, size_t start);
public:
    Args() {}
    Args(const ::std::vector<::std::string>& argv);

    // [Args parse:array] — parse a raw string array (skips no elements)
    /// Parses a raw argument array into an Args.
    YEET_API static Args parse(const ::std::vector<::std::string>& argv);

    // [args flag:"--force"]  — true if the flag was present
    /// True when the given value-less flag was present ("--force"). An argument that carries a value ("--db x.db" or "--db=x.db") is an option, not a flag: ask for it with hasOption: or option:.
    YEET_API bool flag(const ::std::string& f) const { return _flags.count(f) > 0; }

    // [args hasOption:"--db"]  — : there was no way to
    // ask "was this option given?". `has:` / `flag:` are false for `--db x.db` (it is
    // an option, not a flag), and `option:` answers "" both for "absent" and for
    // `--db ""` — so `if ([args has:"--db"]) { … [args option:"--db"] }` silently
    // ignored the option.
    /// True when the given option was given with a value, as "--db x.db" or "--db=x.db" (also when the value is empty). False for a value-less flag: that is flag:.
    YEET_API bool hasOption(const ::std::string& key) const { return _options.count(key) > 0; }

    // [args option:"--output"]  — value string, or "" if not present
    /// The value for an option key, given as "--key value" or "--key=value", or an empty string when it was not given (hasOption: tells "not given" from an empty value).
    YEET_API ::std::string option(const ::std::string& key) const;

    // [args intOption:"--jobs" or:4]  — the option parsed as an Int. Absent → the
    // default; present but not an integer → an Exception naming the flag and the
    // text, never a silent 0 (: `toInt` is an Int?, and a command line is
    // the first place a miss used to vanish into zero).
    /// The option's value parsed as an Int, or the default when it was not given. Throws when it was given but is not an integer.
    YEET_API_AS("intOption:or:") int64_t intOption(const ::std::string& key, int64_t dflt) const {
        auto it = _options.find(key);
        if (it == _options.end()) return dflt;
        auto v = ::Yeet::Core::yeet_string_toInt(it->second);
        if (!v) throw ::Yeet::Core::Exception(key + " expects an integer, got '" + it->second + "'");
        return *v;
    }

    // [args at:0]  — positional argument by index, or "" if out of range
    /// The positional argument at an index, or an empty string when out of range.
    YEET_API ::std::string at(int64_t i) const {
        return (i >= 0 && (size_t)i < _positionals.size()) ? _positionals[i] : ::std::string("");
    }

    // [args first]  — first positional, or ""
    /// The first positional argument, or an empty string when there are none.
    YEET_API ::std::string first() const { return _positionals.empty() ? ::std::string("") : _positionals[0]; }

    // [args positionals]  — all positional arguments as an array
    /// All positional arguments, in order.
    YEET_API ::std::vector<::std::string> positionals() const { return _positionals; }

    // args.count  — number of positional arguments
    /// The number of positional arguments.
    YEET_API int64_t get_count() const { return static_cast<int64_t>(_positionals.size()); }

    // [args raw]  — all args as originally passed (no argv[0])
    /// Every argument as originally passed (excluding argv[0]).
    YEET_API ::std::vector<::std::string> raw() const { return _raw; }

    // [args rawFrom:n]  — raw args starting at index n
    /// The raw arguments from index n onward.
    YEET_API ::std::vector<::std::string> rawFrom(int64_t n) const;

    // [args has:"--force"]  — alias for flag:
    /// True when the given value-less flag was present (an alias for flag:). For an argument that carries a value ("--db x.db"), use hasOption:.
    YEET_API bool has(const ::std::string& f) const { return flag(f); }
};

class OS {
public:
    /// The value of an environment variable, or nil when it is not set.
    YEET_API static ::std::optional<::std::string> environment(const ::std::string& key);

    /// The process's command-line arguments as a string array.
    YEET_API static ::std::vector<::std::string> argsString() {
        return _yeet_os_args;
    }

    /// The process's command-line arguments parsed into an Args.
    YEET_API static Args args() { return Args(_yeet_os_args); }

    /// The process's current working directory.
    YEET_API static ::std::string currentDirectory() {
        ::std::error_code ec; auto p = ::std::filesystem::current_path(ec);
        if (ec) detail::fs_fail(".", "Cannot read the current directory", ec);   // it was deleted, say
        return p.string();
    }
    /// Changes the process's current working directory.
    YEET_API static void setCurrentDirectory(const ::std::string& path) {
        detail::require_path(path, "setCurrentDirectory");
        ::std::error_code ec; ::std::filesystem::current_path(path, ec);
        if (ec) detail::fs_fail(path, "Cannot change directory", ec);
    }
    /// The current user's home directory ("/" when HOME is unset).
    YEET_API static ::std::string homeDir() { const char* h = ::getenv("HOME"); return h ? h : "/"; }

    // executablePath — resolves the true path of the running binary
    /// The resolved path of the running executable.
    YEET_API static ::std::string executablePath();

    /// Ends the process with the given exit code.
    YEET_API static void exit(int64_t code) { ::std::exit(static_cast<int>(code)); }

    /// DANGER — runs a command line through the system shell (`/bin/sh -c`); the whole string is interpreted by the shell, so any metacharacter in untrusted input can inject commands. Prefer `Process` (argv, no shell) for untrusted input. Returns the exit status.
    YEET_API_AS("shell:") static int64_t shell(const ::std::string& command);
    /// Pauses the current thread for the given number of milliseconds. On a lane the lane keeps serving the calls that reach it while it sleeps — a worker's call into one of this thread's objects is answered at once, not when the sleep ends; nothing else runs.
    YEET_API static void sleepMs(int64_t ms) { ::Yeet::Core::rt::yeet_sleep_ms(ms); }

    /// DANGER — runs a command line through the system shell and returns its standard output (one trailing newline stripped); the string is interpreted by the shell, so untrusted input can inject commands. Prefer `Process` (argv, no shell) for untrusted input.
    /// @blocking
    YEET_API_AS("shellCapture:") static ::std::string shellCapture(const ::std::string& command);

    /// Runs a closure once after the given delay in milliseconds, on the main event-loop thread (returns immediately). The closure's captures are copied (it runs later), so it is safe to let the scheduling frame return.
    YEET_API_AS("after:do:") YEET_LANE_CLOSURE(1, main) YEET_CLOSURE_OWNER(1, Invocation) static void after_do(int64_t ms, ::std::function<void()> fn);

    /// Creates a directory at the path, including any missing parents; raises on failure.
    YEET_API static void mkdir(const ::std::string& path);

    /// The names of the entries in a directory.
    YEET_API static ::std::vector<::std::string> listDir(const ::std::string& path);

    /// Copies one file from the source path to the destination path, replacing a file already there; raises for a directory.
    YEET_API_AS("copyFile:to:") static void copyFile(const ::std::string& src, const ::std::string& dst);

    /// Moves or renames a file or directory from the source path to the destination path, across filesystems too (then it is copied and the original removed).
    YEET_API_AS("moveFile:to:") static void moveFile(const ::std::string& src, const ::std::string& dst);

    // write:toFile: — write text to a file, creating or overwriting
    /// Writes text to a file, creating or overwriting it.
    YEET_API_AS("write:toFile:") static void write_toFile(const ::std::string& text, const ::std::string& path);

    /// True when the path is a directory.
    YEET_API static bool isDirectory(const ::std::string& path) {
        ::std::error_code ec; return detail::path_ok(path) && ::std::filesystem::is_directory(path, ec) && !ec;
    }

    /// The size of the file at the path, in bytes.
    YEET_API static int64_t fileSize(const ::std::string& path);


    static ::std::vector<::std::string> _yeet_os_args;
};
// Definition in yeet_foundation_os.cpp to avoid ODR violation

// ---- PROC-1: real subprocess API ----
//
// Safe-by-construction: programs are launched via execvp with an explicit
// argv vector — there is NO shell, so argument values can never be reinterpreted
// as shell syntax (no quoting bugs, no injection).
//
// Two tiers:
//   • Process run:...           one-shot, blocking, captures stdout+stderr.
//   • Process start:... + handle streaming/interactive: feed stdin and read
//     output incrementally, query/wait/terminate the child.
//
// This is the synchronous core. Event-loop-driven readiness handlers
// (onStdout:/onStderr:/onExit:) are deliberately not included here.

// Result of a completed child (returned by the Process run: family). Value type.
// Note: stdout/stderr are exposed to Yeet under those names, but the C++
// accessors are *Bytes()/*Text() because <cstdio> makes `stdout`/`stderr` macros.
struct ProcessResult {
    int64_t _exitCode   = -1;   // exit status; -1 if the child never started
    int64_t _termSignal = 0;    // signal number if killed by a signal, else 0
    ::Yeet::Core::Bytes   _stdout;
    ::Yeet::Core::Bytes   _stderr;

    /// The child's exit status, or -1 if it never started.
    /// @query
    YEET_API int64_t exitCode()   const { return _exitCode; }
    /// The signal number that killed the child, or 0 if it exited normally.
    /// @query
    YEET_API int64_t termSignal() const { return _termSignal; }
    /// True when the child exited with status 0.
    /// @query
    YEET_API bool    succeeded()  const { return _exitCode == 0; }
    /// The child's captured standard output as a Bytes.
    /// @query
    YEET_API_AS("stdout") ::Yeet::Core::Bytes   stdoutBytes() const { return _stdout; }
    /// The child's captured standard error as a Bytes.
    /// @query
    YEET_API_AS("stderr") ::Yeet::Core::Bytes   stderrBytes() const { return _stderr; }
    /// The child's captured standard output as a string.
    /// @query
    YEET_API ::std::string stdoutText() const {
        return ::std::string(_stdout._buf.begin(), _stdout._buf.end());
    }
    /// The child's captured standard error as a string.
    /// @query
    YEET_API ::std::string stderrText() const {
        return ::std::string(_stderr._buf.begin(), _stderr._buf.end());
    }
};

// PROC-4: where one of a child's standard streams goes. Spelt `Stdio.Inherit` etc.
// in Yeet (enum registry). The shape every sibling library converged on (Rust's Stdio::inherit /
// piped / null, Python's None / PIPE / DEVNULL): inherit is the default, because it is what a shell
// does and the only routing that keeps a terminal a terminal for the child.
enum class Stdio : int {
    /// The parent's own stream, as it is: a terminal stays a terminal, a pipe stays a pipe. The default.
    Inherit = 0,
    /// A pipe to the parent: `execute` collects it into the result; a started handle reads it (readStdout / readStderr) or writes it (writeStdin:).
    Capture = 1,
    /// Nowhere (/dev/null).
    Discard = 2
};

// A program to run, and the child once it runs. Reference type (shared_ptr).
//
// PROC-4: a Process is first a DESCRIPTION — `[Process command:argv]` — whose
// streams, working directory and environment are inherited from this process unless routed or
// set; `execute` runs it to completion and `spawn` starts it as a handle. The one-shot statics
// (`run:`, `run:input:`, `run:directory:`, `start:`, `start:directory:`) are sugar over that
// description with all three streams CAPTURED — their original, unchanged behaviour. Synchronous.
/// @lane handle
class Process : public ::std::enable_shared_from_this<Process>, public ::Yeet::Core::rt::Homed {
public:
    int64_t _pid        = -1;
    int     _stdin_fd   = -1;
    int     _stdout_fd  = -1;
    int     _stderr_fd  = -1;
    int     _status     = 0;     // raw waitpid status once reaped
    bool    _reaped     = false;
    // PROC-5: when a standard stream is an inherited controlling terminal, _launch hands the
    // terminal's foreground to the child's process group so it is not stopped as a background
    // job; the parent reclaims the terminal when the child is reaped.
    int     _tty_fd         = -1;    // which inherited fd (0/1/2) is the controlling terminal
    pid_t   _tty_saved_pgrp = -1;    // the foreground group that owned it before, to restore
    bool    _gave_terminal  = false; // the handoff happened and has not yet been reclaimed

    // the description (PROC-4)
    ::std::vector<::std::string> _argv;
    ::std::string _dir;                                           // empty: inherit
    ::std::vector<::std::pair<::std::string, ::std::string>> _env; // overrides on the inherited environment
    Stdio   _route[3] = { Stdio::Inherit, Stdio::Inherit, Stdio::Inherit };
    bool    _launched   = false;
    // TERM-8: pseudo-terminal mode. setTerminalColumns:rows: before spawn makes the child's
    // stdin/stdout/stderr one terminal (the slave of a pty) so it can enter raw mode and sees a
    // real width; the parent holds the master fd and drives it with writeInput: /
    // readOutputTimeout: / resizeTerminalColumns:rows:. Mutually exclusive with the pipe routes.
    bool    _pty        = false;
    int     _pty_master = -1;
    int     _pty_cols   = 80;
    int     _pty_rows   = 24;

    Process() = default;
    ~Process();

    // --- Tier 0 (PROC-4): the description ---
    /// A program to run, as an argv array (no shell; argv[0] is found on PATH). Nothing runs until execute or spawn. Its standard streams, working directory and environment are inherited from this process unless set with setStdin:/setStdout:/setStderr:, setDirectory: and setEnvironment:to:.
    YEET_API static ::Yeet::Core::NonNull<Process> command(const ::std::vector<::std::string>& argv);
    /// The working directory the program starts in (inherited when not set).
    YEET_API void setDirectory(const ::std::string& dir);
    /// Sets one environment variable for the program, on top of the inherited environment.
    YEET_API_AS("setEnvironment:to:") void setEnvironment(const ::std::string& name, const ::std::string& value);
    /// Where the program's standard input comes from: Stdio.Inherit (the default), Stdio.Capture (a pipe written with writeStdin:) or Stdio.Discard.
    YEET_API void setStdin(Stdio route);
    /// Where the program's standard output goes: Stdio.Inherit (the default), Stdio.Capture (collected by execute, read by readStdout on a spawned handle) or Stdio.Discard.
    YEET_API void setStdout(Stdio route);
    /// Where the program's standard error goes: Stdio.Inherit (the default), Stdio.Capture or Stdio.Discard.
    YEET_API void setStderr(Stdio route);
    // TERM-8: the pseudo-terminal routing. Set before execute/spawn; it overrides setStdin:/
    // setStdout:/setStderr: (all three become the one terminal).
    /// Runs the program in a pseudo-terminal of the given size instead of with pipes: its standard input, output and error are one terminal, so it can enter raw mode and sees a real width. Call before spawn (or execute, which then collects all terminal output); drive the running child with writeInput:, readOutputTimeout: and resizeTerminalColumns:rows:. Overrides setStdin:/setStdout:/setStderr:. Columns and rows below 1 are clamped to 1.
    YEET_API_AS("setTerminalColumns:rows:") void setTerminalColumns(int64_t cols, int64_t rows);
    // (Named `execute` / `spawn`, not `run` / `start`: manifest selectors are keyed by word without
    // arity, so an instance `run` would collide with the static `run:` — backlog §4, "selectors are
    // keyed by name without arity".)
    /// Runs the described program to completion and returns its exit status, with any captured streams in the result (inherited and discarded streams read as empty). Throws FilesystemException if it cannot be started.
    /// @blocking
    YEET_API ProcessResult execute();
    /// Starts the described program and returns, leaving this as the handle (pid, isRunning, readStdout, writeStdin:, wait, terminate, …). Throws FilesystemException if it cannot be started.
    YEET_API void spawn();

    // --- Tier 1: one-shot, blocking (sugar: a description with every stream captured) ---
    /// Runs a program to completion (no shell), capturing its stdout and stderr. Throws FilesystemException if the program cannot be started (not found, not executable).
    /// @blocking
    YEET_API static ProcessResult run(const ::std::vector<::std::string>& argv);
    /// Runs a program to completion with the given bytes fed to its stdin, capturing output.
    /// @blocking
    YEET_API_AS("run:input:") static ProcessResult runInput(const ::std::vector<::std::string>& argv, const ::Yeet::Core::Bytes& input);
    /// Runs a program to completion in the given working directory, capturing output. Throws FilesystemException if the program cannot be started or the directory cannot be entered.
    /// @blocking
    YEET_API_AS("run:directory:") static ProcessResult runInDir(const ::std::vector<::std::string>& argv, const ::std::string& dir);

    // --- Tier 2: handle (sugar: a description with every stream captured, started) ---
    /// Spawns a program (no shell) with piped stdin, stdout, and stderr and returns a handle; throws FilesystemException if it cannot be spawned.
    YEET_API static ::Yeet::Core::NonNull<Process> start(const ::std::vector<::std::string>& argv);
    /// Spawns a program in the given working directory and returns a handle; throws FilesystemException if it cannot be spawned.
    YEET_API_AS("start:directory:") static ::Yeet::Core::NonNull<Process> startInDir(const ::std::vector<::std::string>& argv, const ::std::string& dir);

    /// Writes bytes to the child's standard input.
    YEET_API void    writeStdin(const ::Yeet::Core::Bytes& b);
    /// Closes the child's standard input, signalling end of input.
    YEET_API void    closeStdin();
    // TERM-8: driving a terminal child (setTerminalColumns:rows:). Pipes use writeStdin:/readStdout.
    /// Writes bytes to the terminal (the child's input). For a terminal child (setTerminalColumns:rows:); a no-op otherwise.
    YEET_API_AS("writeInput:") void writeInput(const ::Yeet::Core::Bytes& b);
    /// Reads whatever the terminal child has written, waiting up to ms milliseconds (negative waits indefinitely). An empty Bytes means nothing arrived in time, or the child has exited and closed the terminal — check isRunning to tell them apart.
    /// @blocking
    YEET_API_AS("readOutputTimeout:") ::Yeet::Core::Bytes readOutputTimeout(int64_t ms);
    /// Changes the terminal's size and notifies the child (SIGWINCH). Only for a terminal child (setTerminalColumns:rows:); columns and rows below 1 are clamped to 1.
    YEET_API_AS("resizeTerminalColumns:rows:") void resizeTerminalColumns(int64_t cols, int64_t rows);
    /// Reads from the child's standard output (blocking; empty at end of output).
    /// @blocking
    YEET_API ::Yeet::Core::Bytes   readStdout();              // blocking; empty Bytes at EOF
    /// Reads from the child's standard error (blocking; empty at end of output).
    /// @blocking
    YEET_API ::Yeet::Core::Bytes   readStderr();              // blocking; empty Bytes at EOF
    /// The child's process id.
    /// @query
    YEET_API int64_t pid() const { return _pid; }
    /// True while the child is still running (reaps it if it just exited).
    YEET_API bool    isRunning();               // non-blocking; reaps if just exited
    /// Blocks until the child exits and returns its exit code.
    /// @blocking
    YEET_API int64_t wait();                    // block until exit; returns exit code
    /// Asks the child to terminate (SIGTERM).
    YEET_API void    terminate();               // SIGTERM
    /// Forcibly kills the child (SIGKILL).
    YEET_API void    kill();                    // SIGKILL
    /// Sends an arbitrary signal to the child.
    YEET_API void    signalNumber(int64_t sig); // send an arbitrary signal

private:
    // A description with every stream captured (the Tier 1/2 sugar).
    static ::std::shared_ptr<Process> _captured(const ::std::vector<::std::string>& argv, const ::std::string* dir);
    // fork/exec this description: pipes for the Captured streams, /dev/null for the Discarded, the
    // parent's fds for the Inherited; chdir and the environment overrides in the child.
    void _launch();
    // TERM-8: fork/exec this description into a pseudo-terminal (parent keeps the master).
    void _launch_pty();
    // Drive a launched child to completion, collecting the captured stdout/stderr into the result.
    static ProcessResult _runToCompletion(::std::shared_ptr<Process> p, const ::Yeet::Core::Bytes* input);
    // TERM-8: drain a terminal child's output to EOF into the result (execute() on a pty process).
    static ProcessResult _runToCompletionPty(::std::shared_ptr<Process> p);
    int64_t _reap_blocking();
    // PROC-5: restore the controlling terminal's foreground group to the parent. Idempotent
    // (a no-op unless a handoff is outstanding); called from every path that reaps the child.
    void _reclaim_terminal();
};

// ---- PROC-2: signals ----
//
// Named signal constants, sending a signal to any pid, and synchronously waiting
// for one of a set of signals. The wait is the building block for graceful
// shutdown / reload: a daemon sets up, blocks on
//     [Signal waitForAny:[Signal.interrupt, Signal.terminate, Signal.hangup]]
// and tears down (or reloads on hangup) when the signal arrives.
//
// Implemented with the portable POSIX sigprocmask + sigwait pair (works on Linux
// and macOS); no Linux-only signalfd dependency. Event-loop-driven async dispatch
// (a callback that fires while the program keeps working) is intentionally not
// included here — that needs EventLoop and is deferred.
class Signal {
public:
    // Named POSIX signal numbers.
    /// The interrupt signal (SIGINT, Ctrl-C).
    YEET_API static int64_t interrupt() { return SIGINT;  }   // Ctrl-C
    /// The polite-termination signal (SIGTERM).
    YEET_API static int64_t terminate() { return SIGTERM; }   // polite termination
    /// The hang-up signal (SIGHUP), conventionally used to trigger a reload.
    YEET_API static int64_t hangup()    { return SIGHUP;  }   // reload convention
    /// The quit signal (SIGQUIT).
    YEET_API static int64_t quit()      { return SIGQUIT; }
    /// The first user-defined signal (SIGUSR1).
    YEET_API static int64_t user1()     { return SIGUSR1; }
    /// The second user-defined signal (SIGUSR2).
    YEET_API static int64_t user2()     { return SIGUSR2; }
    /// The kill signal (SIGKILL), which cannot be caught.
    YEET_API static int64_t kill()      { return SIGKILL; }   // uncatchable
    /// The stop signal (SIGSTOP), which cannot be caught.
    YEET_API static int64_t stop()      { return SIGSTOP; }   // uncatchable
    /// The continue signal (SIGCONT).
    YEET_API static int64_t cont()      { return SIGCONT; }
    /// The window-size-change signal (SIGWINCH), delivered when the terminal is resized.
    YEET_API static int64_t windowChange() { return SIGWINCH; }   // terminal resize
    /// The terminal-stop signal (SIGTSTP, Ctrl-Z), which suspends the process.
    YEET_API static int64_t terminalStop()  { return SIGTSTP; }   // Ctrl-Z
    /// The abort signal (SIGABRT).
    YEET_API static int64_t abort()     { return SIGABRT; }
    /// The alarm signal (SIGALRM).
    YEET_API static int64_t alarm()     { return SIGALRM; }
    /// The child-status-change signal (SIGCHLD).
    YEET_API static int64_t child()     { return SIGCHLD; }
    /// The broken-pipe signal (SIGPIPE).
    YEET_API static int64_t pipe()      { return SIGPIPE; }

    // Send a signal to an arbitrary process. Returns true on success.
    /// Sends a signal to a process; true on success.
    YEET_API_AS("sendTo:signal:") static bool sendTo(int64_t pid, int64_t sig);

    // Block until one of `sigs` is delivered; returns the signal number received
    // (or -1 on error / empty set). Blocks the signals first so their default
    // dispositions don't fire. Single-threaded use; a multithreaded program must
    // block these signals in every thread before relying on this.
    /// Blocks until one of the given signals is delivered and returns its number (-1 on error or an empty set).
    /// @blocking
    YEET_API static int64_t waitForAny(const ::std::vector<int64_t>& sigs);
    // Convenience: block for a single signal.
    /// Blocks until the given signal is delivered and returns its number.
    /// @blocking
    YEET_API static int64_t waitFor(int64_t sig);
};

class Path {
public:
    /// Joins two path components with the platform separator.
    YEET_API_AS("join:with:") static ::std::string join(const ::std::string& a, const ::std::string& b) {
        return (::std::filesystem::path(a) / b).string();
    }

    /// The final component of a path.
    YEET_API static ::std::string basename(const ::std::string& p) { return ::std::filesystem::path(p).filename().string(); }
    /// The parent-directory part of a path.
    YEET_API static ::std::string dirname(const ::std::string& p) { return ::std::filesystem::path(p).parent_path().string(); }
    /// The file extension of a path, including the leading dot.
    YEET_API static ::std::string extension(const ::std::string& p) { return ::std::filesystem::path(p).extension().string(); }
    /// The final path component without its extension.
    YEET_API static ::std::string stem(const ::std::string& p) { return ::std::filesystem::path(p).stem().string(); }
    /// A canonical form of the path, resolving ".", "..", and any existing symlinked prefix.
    YEET_API static ::std::string normalize(const ::std::string& p) {
        detail::require_path(p, "normalize");
        ::std::error_code ec; auto r = ::std::filesystem::weakly_canonical(p, ec);
        if (ec) detail::fs_fail(p, "Cannot normalize path", ec);
        return r.string();
    }

    /// True when something exists at the path.
    YEET_API static bool exists(const ::std::string& p) { ::std::error_code ec; return detail::path_ok(p) && ::std::filesystem::exists(p, ec) && !ec; }
    /// True when the path is a regular file.
    YEET_API static bool isFile(const ::std::string& p) { ::std::error_code ec; return detail::path_ok(p) && ::std::filesystem::is_regular_file(p, ec) && !ec; }
    /// True when the path is a directory.
    YEET_API static bool isDirectory(const ::std::string& p) { ::std::error_code ec; return detail::path_ok(p) && ::std::filesystem::is_directory(p, ec) && !ec; }

    /// The path made absolute against the current directory.
    YEET_API static ::std::string absolute(const ::std::string& p) {
        detail::require_path(p, "absolute");
        ::std::error_code ec; auto r = ::std::filesystem::absolute(p, ec);
        if (ec) detail::fs_fail(p, "Cannot make path absolute", ec);
        return r.string();
    }

    // root:contains: — the check to run before opening a path you did not write
    // (a request line, an archive entry, a config `include`). `requested` is
    // joined to `root` and resolved the way the kernel will resolve it — ".",
    // "..", and every symlink that exists along the way — and the result must
    // still lie under the resolved root, on a component boundary ("/srv/data2"
    // is not inside "/srv/data"). The root itself ("" or ".") counts as inside.
    //
    // Always false: an absolute `requested` (join:with: would discard the root,
    // so a caller that passes the check and then joins must be joining the same
    // thing); a `..` that climbs out; a symlink under the root that points out
    // of it. A relative root is taken against the current directory. Components
    // that do not exist yet are resolved lexically, so a path about to be created
    // can be checked too.
    //
    // Symlinks are followed by hand, component by component, the way the kernel
    // walks them: a link is spliced in whether or not its target exists (a
    // dangling link that points outside the root is still outside — opening it
    // for writing would create the file there), and a chain longer than 40 hops
    // (the kernel's limit) is false.
    //
    // Not covered: a link created between this check and the open (no realpath-
    // based check can close that window; it needs openat2(RESOLVE_BENEATH)).
    // Check, then open promptly, and keep the root writable only by yourself.
    /// True when `requested`, joined to `root`, stays inside the root once ".", ".." and every symlink on the way are resolved; false for an absolute `requested`, a `..` that escapes, or a link that points outside. A relative root is taken against the current directory.
    YEET_API_AS("root:contains:") static bool contains(const ::std::string& root, const ::std::string& requested) {
        namespace fs = ::std::filesystem;
        // F-2: a NUL ends the path the kernel will open but not the text examined here, so
        // "link\0" hid a symlink from the walk below. Such a path is never inside.
        if (!detail::path_ok(root) || !detail::path_ok(requested)) return false;
        if (fs::path(requested).is_absolute()) return false;
        ::std::error_code ec;
        fs::path r = fs::weakly_canonical(fs::absolute(root, ec), ec);
        if (ec) return false;
        ::std::string rs = r.string();
        while (rs.size() > 1 && rs.back() == '/') rs.pop_back();   // "/srv/www/" → "/srv/www"; "/" stays
        r = rs;

        // Walk `requested` under the resolved root. `todo` is the queue of
        // components still to apply; a symlink's target is pushed to its front.
        ::std::deque<fs::path> todo;
        for (const auto& c : fs::path(requested)) todo.push_back(c);
        fs::path cur = r;
        int hops = 0;
        while (!todo.empty()) {
            const fs::path c = todo.front(); todo.pop_front();
            if (c.empty() || c == ".") continue;
            if (c == "..") { if (cur.has_parent_path() && cur != cur.root_path()) cur = cur.parent_path(); continue; }
            cur /= c;
            if (!fs::is_symlink(cur, ec)) continue;            // a missing component is plain: resolved lexically
            if (++hops > 40) return false;
            const fs::path target = fs::read_symlink(cur, ec);
            if (ec) return false;
            cur = cur.parent_path();
            ::std::deque<fs::path> head;
            for (const auto& tc : target) head.push_back(tc);
            if (target.is_absolute()) { cur = target.root_path(); head.pop_front(); }
            todo.insert(todo.begin(), head.begin(), head.end());
        }

        const ::std::string ps = cur.string();
        if (ps == rs) return true;
        if (rs == "/") return !ps.empty() && ps.front() == '/';
        return ps.size() > rs.size() && ps.compare(0, rs.size(), rs) == 0 && ps[rs.size()] == '/';
    }
};


// ---- PROC-5: network interface addresses (kavik #2) -------------------------
// One local interface address from getifaddrs(3) — a record a program reads,
// never sends to. IPv4 (matching the Sockets module's IPv4-first surface);
// an interface with several addresses appears once per address. Property-only
// (the YEET_PROP method form, as ProcessResult/UnixSocket read): a.name,
// a.ipv4, a.netmask, a.isLoopback, a.isUp.
/// @lane record
class InterfaceAddress {
public:
    ::std::string _name;
    ::std::string _ipv4;
    ::std::string _netmask;
    bool _isLoopback = false;
    bool _isUp = false;

    /// The interface name ("eth0", "wlan0", "lo").
    /// @query
    YEET_API ::std::string name() const { return _name; }
    /// The interface's IPv4 address, dotted-quad.
    /// @query
    YEET_API ::std::string ipv4() const { return _ipv4; }
    /// The address's netmask, dotted-quad ("255.255.255.0") — with ipv4, enough to compute the subnet.
    /// @query
    YEET_API ::std::string netmask() const { return _netmask; }
    /// True for the loopback interface.
    /// @query
    YEET_API bool isLoopback() const { return _isLoopback; }
    /// True when the interface is up.
    /// @query
    YEET_API bool isUp() const { return _isUp; }
};

// ---- PROC-3: process & system introspection --------------------------------
// Read-only facts about this process and the machine. Distinct from Process
// (which spawns/manages child processes).
class System {
public:
    /// This process's id.
    YEET_API static int64_t pid();
    /// The parent process's id.
    YEET_API static int64_t parentPid();
    /// The number of online CPUs.
    YEET_API static int64_t cpuCount();           // online CPUs
    /// Total physical memory, in bytes.
    YEET_API static int64_t totalMemory();        // bytes
    /// Free physical memory, in bytes.
    YEET_API static int64_t freeMemory();         // bytes
    /// The system uptime, in seconds.
    YEET_API static int64_t uptimeSeconds();
    /// The 1-minute load average.
    YEET_API static double  loadAverage1m();      // 1-minute load average
    /// The real user id.
    YEET_API static int64_t userId();             // real uid
    /// The real group id.
    YEET_API static int64_t groupId();            // real gid
    /// The login name for the real user id (empty if unknown).
    YEET_API static ::std::string userName();     // login name for the real uid ("" if unknown)
    /// True when the effective user id is 0.
    YEET_API static bool    isRoot();             // effective uid == 0
    /// The machine's host name.
    YEET_API static ::std::string hostName();
    /// This machine's IPv4 interface addresses (getifaddrs), as InterfaceAddress records — name, ipv4, netmask, isLoopback, isUp. Loopback included (filter with isLoopback); empty on failure. A host shows "reachable at <ipv4>" and a discovery sweep derives its subnet from ipv4 + netmask.
    YEET_API static ::std::vector<::std::shared_ptr<InterfaceAddress>> localAddresses();
    /// Every process id currently present, as strings.
    YEET_API static ::std::vector<::std::string> processIds();      // every PID currently in /proc, as strings
    /// The command name for a process id (empty if it is gone).
    YEET_API static ::std::string processName(int64_t pid);          // comm for a PID ("" if gone)
};


// ---- FS-6: filesystem watching (inotify) -----------------------------------
// Watch a file or directory for changes. WatchEvent is a handle so a timed wait
// can return nil when nothing happened.
/// @lane record
class WatchEvent {
public:
    ::std::string _name;          // entry within a watched directory ("" = the watched path itself)
    ::std::string _kind;          // "created" | "modified" | "deleted" | "moved"
    bool _isDir = false;

    /// The changed entry within a watched directory (empty for the watched path itself).
    /// @query
    YEET_API ::std::string name() const { return _name; }
    /// What happened: "created", "modified", "deleted", or "moved".
    YEET_API ::std::string kind() const { return _kind; }
    /// True when the changed entry is a directory.
    YEET_API bool isDirectory() const { return _isDir; }
};
using WatchEventPtr = ::std::shared_ptr<WatchEvent>;

/// @lane handle
class FileWatcher : public ::Yeet::Core::rt::Homed {
public:
    int _fd = -1;
    int _wd = -1;
    ::std::vector<WatchEventPtr> _queue;

    FileWatcher() = default;
    ~FileWatcher() { close(); }
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    /// Starts watching a file or directory for changes. Throws FilesystemException (with the path and OS reason) if inotify cannot be set up or the path cannot be watched; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<FileWatcher> watch(const ::std::string& path);
    /// Blocks for the next change event; nil if the watcher was closed or reading it failed.
    /// @blocking
    YEET_API WatchEventPtr next();                       // block for the next event
    /// Waits up to the given milliseconds for the next event; nil if nothing arrived in time.
    /// @blocking
    YEET_API WatchEventPtr nextTimeoutMs(int64_t ms);    // nil if nothing arrived in time
    /// Stops watching and releases resources.
    YEET_API void close();

private:
    bool _fill(int64_t timeoutMs);              // read+parse events; false on timeout
};
using FileWatcherPtr = ::std::shared_ptr<FileWatcher>;

class UnixSocketException : public ::Yeet::Core::Exception {
public:
    explicit UnixSocketException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

// ---- AF_UNIX (Unix domain) stream sockets — NET-3 ----
// Moved from the Sockets module: local IPC is an OS facility and needs no networking
// (imports design, package boundary). Uses only Bytes.
//
// Local IPC over the filesystem (or the Linux abstract namespace). Blocking
// semantics, like the Sockets module's TCP Socket. Beyond plain byte streams these
// support SCM_RIGHTS file-descriptor passing — handing an open fd to a peer
// process, the basis for privilege separation and socket/file handoff.
//
// A path beginning with nothing special is a filesystem socket; the *Abstract
// variants use the Linux abstract namespace (a leading NUL, no filesystem
// entry). connectAbstract:/listenOnAbstract: take the name without the NUL.
/// @lane handle
class UnixSocket : public ::std::enable_shared_from_this<UnixSocket>, public ::Yeet::Core::rt::Homed {
public:
    int _fd = -1;
    bool _connected = false;
    int64_t _read_timeout_ms = 0;      // 0: reads wait as long as it takes (setReadTimeoutMs:)

    UnixSocket() = default;
    ~UnixSocket() { if (_fd >= 0) ::close(_fd); }

    // + connectPath: / connectAbstract:  → connect a stream socket. nullptr on failure.
    /// Connects a stream socket to a filesystem path. Throws UnixSocketException (with the path and OS reason) on failure; the result is never null.
    /// @blocking
    YEET_API static ::Yeet::Core::NonNull<UnixSocket> connectPath(const ::std::string& path);
    /// Connects a stream socket to a Linux abstract-namespace name. Throws UnixSocketException (with the name and OS reason) on failure; the result is never null.
    /// @blocking
    YEET_API static ::Yeet::Core::NonNull<UnixSocket> connectAbstract(const ::std::string& name);

    // + listenOnPath: / listenOnAbstract:  → bind + listen. listenOnPath: unlinks
    //   any stale socket file first. nullptr on failure.
    /// Binds and listens on a filesystem path (unlinking any stale socket first). Throws UnixSocketException (with the path and OS reason) on failure; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<UnixSocket> listenOnPath(const ::std::string& path);
    /// Binds and listens on a Linux abstract-namespace name. Throws UnixSocketException (with the name and OS reason) on failure; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<UnixSocket> listenOnAbstract(const ::std::string& name);

    /// Blocks for the next incoming connection and returns it. Throws UnixSocketException if the accept fails (the listener was closed or interrupted); the result is never null.
    /// @blocking
    YEET_API ::Yeet::Core::NonNull<UnixSocket> accept();
    /// Waits up to the given milliseconds for a connection; nil if none arrived in time (throws UnixSocketException if the accept itself fails).
    /// @blocking
    YEET_API ::std::shared_ptr<UnixSocket> acceptTimeoutMs(int64_t timeout_ms);

    // reads had no time limit at all, so one client
    // that connected and sent nothing held its reader for ever — on the shared event
    // loop, the whole server. (accept already had acceptTimeoutMs:.) The same call the
    // TCP Socket has.
    /// Sets how long one read (readBytes:, readLine, receiveFd) may wait for the peer, in milliseconds; a read that gets nothing in that time throws UnixSocketException and the socket stays open. 0, the default, waits without limit. Raises for a negative value.
    YEET_API void setReadTimeoutMs(int64_t ms);

    /// Reads exactly n bytes; raises at end of input, or when the peer sends nothing for longer than setReadTimeoutMs: allows.
    /// @blocking
    YEET_API ::Yeet::Core::Bytes         readBytes(int64_t n);    // exactly n bytes; throws at EOF
    /// Reads a line from the socket; the line read so far at end of input. Raises when the peer sends nothing for longer than setReadTimeoutMs: allows.
    /// @blocking
    YEET_API ::std::string readLine();
    /// Writes all of the given bytes to the socket.
    YEET_API void          writeBytes(const ::Yeet::Core::Bytes& b);
    /// Writes a string to the socket.
    YEET_API void          writeString(const ::std::string& s);

    // SCM_RIGHTS fd passing. sendFd: transmits a duplicate of `fd` to the peer
    // (with a one-byte payload, since some kernels reject ancillary-only msgs).
    // receiveFd returns a new descriptor in this process referring to the same
    // open file, or -1 if none arrived. The caller owns the returned fd.
    /// Sends a duplicate of an open file descriptor to the peer (SCM_RIGHTS).
    YEET_API void    sendFd(int64_t fd);
    /// Receives a file descriptor from the peer, or -1 if none arrived; the caller owns it. Raises when the peer sends nothing for longer than setReadTimeoutMs: allows.
    /// @blocking
    YEET_API int64_t receiveFd();

    /// Closes the socket.
    YEET_API void close();
    /// True while the socket is connected.
    YEET_API bool get_isConnected() const { return _connected; }
    /// The underlying file descriptor.
    /// @query
    YEET_API int  rawFd() const { return _fd; }
};

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_LANE_CLOSURE
#undef YEET_CLOSURE_OWNER

}  // namespace Yeet::Foundation::OS
