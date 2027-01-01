// yeet_hardware_serial.cpp — the C ABI of Yeet.Hardware.Serial over POSIX termios.
// Plain C-style code behind extern "C": no Yeet or C++ types cross it (R2), which
// keeps the boundary portable and bindable from other languages.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_hardware_serial.h"

#include <termios.h>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>

namespace Yeet {
namespace Hardware {
namespace Serial {
namespace {

// The concrete handle behind the opaque pointer.
struct Port {
    int fd;
};

// Review : every standard rate the system has a constant
// for, and no substitute for the rest. There used to be five rates and "anything else is
// 9600" — open:… baud:230400, or a typo, opened at 9600 and exchanged nonsense without a
// word. `known` says whether the rate is one of these; open:baud: raises when it is not.
speed_t baud_to_speed(int64_t baud, bool& known) {
    known = true;
    switch (baud) {
        case 50:      return B50;
        case 75:      return B75;
        case 110:     return B110;
        case 134:     return B134;
        case 150:     return B150;
        case 200:     return B200;
        case 300:     return B300;
        case 600:     return B600;
        case 1200:    return B1200;
        case 1800:    return B1800;
        case 2400:    return B2400;
        case 4800:    return B4800;
        case 9600:    return B9600;
        case 19200:   return B19200;
        case 38400:   return B38400;
        case 57600:   return B57600;
        case 115200:  return B115200;
        case 230400:  return B230400;
        case 460800:  return B460800;
        case 500000:  return B500000;
        case 576000:  return B576000;
        case 921600:  return B921600;
        case 1000000: return B1000000;
        case 1152000: return B1152000;
        case 1500000: return B1500000;
        case 2000000: return B2000000;
        case 2500000: return B2500000;
        case 3000000: return B3000000;
        case 3500000: return B3500000;
        case 4000000: return B4000000;
        default:      known = false; return B0;
    }
}

}  // namespace
}  // namespace Serial
}  // namespace Hardware
}  // namespace Yeet

using ::Yeet::Hardware::Serial::Port;

extern "C" {

void* yeet_hardware_serial_open(const char* path, int64_t baud) {
    if (!path) return nullptr;
    bool known = false;
    const speed_t spd = ::Yeet::Hardware::Serial::baud_to_speed(baud, known);
    if (!known) return nullptr;        // H-7: never a substitute rate (the C++ wrapper raises before coming here)
    int fd = ::open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);   // close-on-exec, as everywhere else
    if (fd < 0) return nullptr;

    struct termios tty;
    ::memset(&tty, 0, sizeof(tty));
    if (::tcgetattr(fd, &tty) != 0) { ::close(fd); return nullptr; }

    ::cfsetispeed(&tty, spd);
    ::cfsetospeed(&tty, spd);

    tty.c_cflag |= (CLOCAL | CREAD);                  // local line, enable the receiver
    tty.c_cflag &= ~CSIZE; tty.c_cflag |= CS8;         // 8 data bits
    tty.c_cflag &= ~PARENB;                            // no parity
    tty.c_cflag &= ~CSTOPB;                            // 1 stop bit
    tty.c_lflag &= ~(ICANON | ECHO | ECHOE | ECHONL | ISIG | IEXTEN);   // raw input
    // the input flags were inherited from whatever the line had, and
    // a serial line's default has ICRNL set — every 0x0D byte received was handed to the
    // program as 0x0A. For text that is a line ending; for a binary protocol it is corrupt
    // data. The same family is cleared here as cfmakeraw clears: no CR/NL translation
    // either way, no stripping to 7 bits, no parity marking, no break-to-signal.
    tty.c_iflag &= ~(IXON | IXOFF | IXANY                               // no software flow control
                     | ICRNL | INLCR | IGNCR | ISTRIP | BRKINT | PARMRK | IGNBRK | INPCK);
    tty.c_oflag &= ~OPOST;                             // raw output
    tty.c_cc[VMIN] = 0; tty.c_cc[VTIME] = 0;           // non-blocking reads

    if (::tcsetattr(fd, TCSANOW, &tty) != 0) { ::close(fd); return nullptr; }

    return new Port{fd};
}

int64_t yeet_hardware_serial_write(void* handle, const char* data, int64_t len) {
    if (!handle || (!data && len > 0) || len < 0) return -1;
    int fd = static_cast<Port*>(handle)->fd;
    ::ssize_t n = ::write(fd, data, static_cast<size_t>(len));
    // (found by demos/serial-link): the port is O_NONBLOCK, so a write while the
    // line's output buffer is full fails with EAGAIN. That was reported as -1, "error", the
    // same as a pulled adapter, and a program sending more than the buffer holds (64 KiB to a
    // device not reading yet) died at random. As with the read: "can't take bytes right
    // now" is 0, written again later; anything else is -1 with errno left for the caller.
    if (n < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
    return static_cast<int64_t>(n);
}

int64_t yeet_hardware_serial_read(void* handle, char* out, int64_t cap) {
    if (!handle || !out || cap < 0) return -1;
    int fd = static_cast<Port*>(handle)->fd;
    ::ssize_t n = ::read(fd, out, static_cast<size_t>(cap));
    // EVERY failure used to be reported as "no data pending" —
    // including the one that matters, the adapter being unplugged (EIO). The program saw a
    // quiet line for ever. Only "nothing to read right now" is 0; anything else is -1 with
    // errno left for the caller.
    if (n < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
    if (n == 0 && cap > 0) {
        // With VMIN = 0 a read of an idle line answers 0 — and so does a read of a line
        // that has hung up. The line's settings can still be asked for only while the
        // device is there (a hung-up terminal answers EIO), which tells the two apart.
        struct termios probe;
        if (::tcgetattr(fd, &probe) != 0) return -1;
    }
    return static_cast<int64_t>(n);
}

void yeet_hardware_serial_close(void* handle) {
    if (!handle) return;
    Port* port = static_cast<Port*>(handle);
    if (port->fd >= 0) ::close(port->fd);
    delete port;
}

int32_t yeet_hardware_serial_baud_supported(int64_t baud) {
    bool known = false;
    (void)::Yeet::Hardware::Serial::baud_to_speed(baud, known);
    return known ? 1 : 0;
}

int32_t yeet_hardware_serial_is_open(void* handle) {
    if (!handle) return 0;
    return static_cast<Port*>(handle)->fd >= 0 ? 1 : 0;
}

}  // extern "C"
