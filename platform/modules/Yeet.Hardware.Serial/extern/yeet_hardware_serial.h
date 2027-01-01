// yeet_hardware_serial.h — Yeet.Hardware.Serial: serial ports over POSIX termios.
//
// The reference implementation of the native wad contract
// (docs/yeet_native_wad_contract_*.md): every name comes from the module's path
// (R1: namespace ::Yeet::Hardware::Serial, C prefix yeet_hardware_serial_, files
// and library yeet_hardware_serial), the boundary is a flat C ABI (R2), this
// header compiles on its own after Core's (R3), the manifest names everything
// (R4), and a port is a handle, released with its last reference (R5).
//
//   import Yeet.Hardware.Serial: SerialPort;
//   SerialPort p = [SerialPort open:"/dev/ttyUSB0" baud:115200];
//   if (p) { [p writeString:"hello"]; }     // closes with its last reference
//
// The C ABI is the source of truth: extern "C", fixed-width types, an opaque
// handle; no C++ types and no exceptions cross it. The C++ view, SerialPort, is
// the only place that converts to Yeet types and the only place that throws.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"   // Bytes (readBytes:), and Core: NativeHandle, HandleClosedException
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end, so defining ours earlier would let that #undef remove it. No-ops in a
// normal build. The extern "C" ABI below is NOT marked — a module's flat C ABI (R2) is declared
// in the stub's `abi` block, not derived from marks.
//
// Return nullability (null-safety, Option A): the stub sets "derive_ptr_nullability". SerialPort
// is a handle (a NativeHandle passed by value), so open:baud: returns no pointer at all and
// nothing here is nullable or wrapped; the flag records that this module's surface is derived.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

// ── The C ABI ─────────────────────────────────────────────────────────────────
extern "C" {
    // Open `path` at `baud` (a standard rate from 50 to 4000000). Returns an opaque
    // handle, or nullptr when the port can't be opened (no such device, no permission,
    // attributes refused, or a rate that is not one of those).
    void*   yeet_hardware_serial_open(const char* path, int64_t baud);

    // Write up to `len` bytes from `data`. Returns the number written: fewer than `len`, or 0,
    // when the line's output buffer is full (write the rest again later), or -1 on error.
    int64_t yeet_hardware_serial_write(void* handle, const char* data, int64_t len);

    // Read up to `cap` bytes into `out`. Returns the number read (0 when none
    // are pending), or -1 on error.
    int64_t yeet_hardware_serial_read(void* handle, char* out, int64_t cap);

    // Close the port and free the handle: SerialPort's release function (R5).
    // Accepts nullptr, never throws, may run on any thread.
    void    yeet_hardware_serial_close(void* handle);

    // 1 when `handle` is an open port, 0 otherwise (nullptr included).
    int32_t yeet_hardware_serial_is_open(void* handle);

    // 1 when `baud` is a rate open can set (the standard rates from 50 to 4000000), else 0.
    int32_t yeet_hardware_serial_baud_supported(int64_t baud);
}

namespace Yeet {
namespace Hardware {
namespace Serial {

// SerialPort — the Yeet type (R0) and the C++ view over the C ABI (R2). It is a
// handle (R5): it derives from Core's NativeHandle, so copies share the port,
// the port closes with its last reference or at `close`, whichever comes
// first, and `close` and `isOpen` come from there. A port that failed to open
// is closed: it tests false, `close` is harmless, and every other operation
// throws HandleClosedException.
/// @lane handle
class SerialPort : public ::Yeet::Core::NativeHandle {
public:
    using ::Yeet::Core::NativeHandle::NativeHandle;

    /// Open the serial port at the given path and baud rate: one of the standard rates from 50 to 4000000 (9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1000000, …). Throws for any other rate. A port that fails to open tests as closed.
    YEET_API_AS("open:baud:") static SerialPort open(const ::std::string& path, int64_t baud) {
        // a NUL in the path would open the device named by the part
        // before it. That is a failed open: the port tests as closed.
        // an unsupported rate raises — it is a mistake in the program,
        // not a device that is missing, and it used to open at 9600 instead.
        if (!yeet_hardware_serial_baud_supported(baud))
            throw ::Yeet::Core::Exception("SerialPort open:baud:: " + ::std::to_string(baud) + " is not a supported baud rate "
                                          "(the standard rates from 50 to 4000000, such as 9600, 115200, 230400, 921600)");
        if (path.find('\0') != ::std::string::npos) return SerialPort(nullptr, &yeet_hardware_serial_close);
        return SerialPort(yeet_hardware_serial_open(path.c_str(), baud), &yeet_hardware_serial_close);
    }

    /// Write a string to the port; returns the number of bytes written (fewer, or 0, while the line's output buffer is full: write the rest again), or -1 on error.
    YEET_API_AS("writeString:") int64_t writeString(const ::std::string& data) {
        return yeet_hardware_serial_write(raw("SerialPort"), data.data(), static_cast<int64_t>(data.size()));
    }

    /// Read up to count bytes from the port; empty when none are pending. Throws if the port has failed (for example the adapter was unplugged).
    YEET_API_AS("readBytes:") ::Yeet::Core::Bytes readBytes(int64_t count) {
        void* handle = raw("SerialPort");
        if (count <= 0) return ::Yeet::Core::Bytes();
        // H-5: "up to count" — the buffer is not sized by the caller's number alone
        // (readBytes: with a huge count allocated that much before reading anything).
        const int64_t want = count < (int64_t(1) << 20) ? count : (int64_t(1) << 20);
        ::std::vector<char> buf(static_cast<size_t>(want));
        int64_t got = yeet_hardware_serial_read(handle, buf.data(), want);
        if (got < 0)   // H-3: a real failure, not "nothing pending"
            throw ::Yeet::Core::Exception(::std::string("SerialPort readBytes: the port failed: ") + ::std::strerror(errno));
        if (got == 0) return ::Yeet::Core::Bytes();
        return ::Yeet::Core::Bytes(buf.data(), static_cast<size_t>(got));
    }
};

}  // namespace Serial
}  // namespace Hardware
}  // namespace Yeet

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
