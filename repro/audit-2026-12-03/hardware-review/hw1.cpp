// What I2C, SPI and USB put on the wire for arguments that do not fit, and what a serial port
// does with binary data and with an adapter that goes away. No hardware: ioctl is replaced
// in this program by a recorder, and the serial port is a pseudo-terminal.
#include "yeet_hardware_i2c.h"
#include "yeet_hardware_spi.h"
#include "yeet_hardware_usb.h"
#include "yeet_hardware_serial.h"
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <linux/spi/spidev.h>
#include <linux/usbdevice_fs.h>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <pty.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
static std::string g_wire;
extern "C" int ioctl(int, unsigned long req, ...) {        // the recorder
    va_list ap; va_start(ap, req); void* arg = va_arg(ap, void*); va_end(ap); char b[200];
    if (req == I2C_RDWR) { auto* d = (i2c_rdwr_ioctl_data*)arg; auto& m = d->msgs[0];
        snprintf(b, sizeof b, "to device 0x%02X, %u byte(s)%s", m.addr, m.len, (m.flags & I2C_M_RD) ? " to read" : ""); g_wire = b;
        if (!(m.flags & I2C_M_RD) && m.len == 2) { snprintf(b, sizeof b, ": register 0x%02X, value %u", m.buf[0], m.buf[1]); g_wire += b; } return 0; }
    if (req == SPI_IOC_WR_MODE) { snprintf(b, sizeof b, "mode %u", *(uint8_t*)arg); g_wire = b; return 0; }
    if (req == SPI_IOC_WR_MAX_SPEED_HZ) { snprintf(b, sizeof b, "%u Hz", *(uint32_t*)arg); g_wire = b; return 0; }
    if (req == SPI_IOC_WR_BITS_PER_WORD) { snprintf(b, sizeof b, "%u bits", *(uint8_t*)arg); g_wire = b; return 0; }
    if (req == USBDEVFS_CONTROL) { auto* c = (usbdevfs_ctrltransfer*)arg; snprintf(b, sizeof b, "request 0x%02X, wLength %u, timeout %u ms%s", c->bRequest, c->wLength, c->timeout, c->timeout == 0 ? " (0 = wait for ever)" : ""); g_wire = b; return c->wLength; }
    if (req == USBDEVFS_BULK) { auto* t = (usbdevfs_bulktransfer*)arg; snprintf(b, sizeof b, "endpoint 0x%02X, %u bytes, timeout %u ms", t->ep, t->len, t->timeout); g_wire = b; return 0; }
    g_wire = "(other ioctl)"; return 0;
}
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(5); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception: ") + e.what(); }
        printf("   %-50s -> %s\n", what, r.substr(0, 140).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-50s -> PROCESS KILLED\n", what);
}
using namespace Yeet::Hardware;
static std::string hex(const Yeet::Core::Bytes& b) { std::string s; char t[4]; for (unsigned char c : b._buf) { snprintf(t, sizeof t, "%02X ", c); s += t; } return s; }
int main() {
    int nul = open("/dev/null", O_RDWR);
    printf("== I2C: what goes on the wire\n");
    child("writeByte:42 toRegister:0x10 onDevice:0x50", [&] { I2C::I2CBus b(dup(nul)); b.writeByte(42, 0x10, 0x50); return g_wire; });
    child("writeByte:300 toRegister:0x10 onDevice:0x50", [&] { I2C::I2CBus b(dup(nul)); b.writeByte(300, 0x10, 0x50); return g_wire; });
    child("writeByte:1 toRegister:0x1F0 onDevice:0x50", [&] { I2C::I2CBus b(dup(nul)); b.writeByte(1, 0x1F0, 0x50); return g_wire; });
    child("writeByte:1 toRegister:0 onDevice:0x10050", [&] { I2C::I2CBus b(dup(nul)); b.writeByte(1, 0, 0x10050); return g_wire; });
    child("write: 65537 bytes toDevice:0x50", [&] { I2C::I2CBus b(dup(nul)); bool ok = b.write(Yeet::Core::Bytes(std::string(65537, 'x').data(), 65537), 0x50); return g_wire + (ok ? "; answered true" : "; answered false"); });
    child("read: 65537 fromDevice:0x50", [&] { I2C::I2CBus b(dup(nul)); auto r = b.read(65537, 0x50); return g_wire + "; returned " + std::to_string(r._buf.size()) + " bytes"; });
    printf("== SPI: what is set\n");
    child("setMode:260", [&] { SPI::SPIDevice d(dup(nul)); d.setMode(260); return g_wire; });
    child("setSpeedHz:4294968296 (2^32 + 1000)", [&] { SPI::SPIDevice d(dup(nul)); d.setSpeedHz(4294968296LL); return g_wire; });
    child("setSpeedHz:-1", [&] { SPI::SPIDevice d(dup(nul)); d.setSpeedHz(-1); return g_wire; });
    child("setBitsPerWord:264", [&] { SPI::SPIDevice d(dup(nul)); d.setBitsPerWord(264); return g_wire; });
    printf("== USB: what is sent\n");
    auto dev = [&] { auto d = std::make_shared<USB::USBDevice>(); d->_fd = dup(nul); return d; };
    child("controlOut request:0x1FF, 10 bytes, timeout 1000", [&] { dev()->controlOut(0x40, 0x1FF, 0, 0, Yeet::Core::Bytes("0123456789", 10), 1000); return g_wire; });
    child("controlOut 70000 bytes", [&] { auto n = dev()->controlOut(0x40, 1, 0, 0, Yeet::Core::Bytes(std::string(70000, 'x').data(), 70000), 1000); return g_wire + "; reported " + std::to_string(n) + " bytes transferred"; });
    child("controlIn length:8 timeoutMs:4294967296 (2^32)", [&] { dev()->controlIn(0xC0, 1, 0, 0, 8, 4294967296LL); return g_wire; });
    child("bulkRead length: 2^40", [&] { dev()->bulkRead(1, 1LL << 40, 1000); return g_wire; });
    child("bulkWrite timeoutMs:-1", [&] { dev()->bulkWrite(1, Yeet::Core::Bytes("ab", 2), -1); return g_wire; });
    printf("== Serial (a pseudo-terminal stands in for the line)\n");
    child("the device sends 0D 0A 11 13 FF 00; readBytes: gives", [] { int m, s; char name[128]; openpty(&m, &s, name, nullptr, nullptr); close(s);
        auto port = Serial::SerialPort::open(name, 115200); if (!port) return std::string("could not open the pty");
        const unsigned char data[] = {0x0D, 0x0A, 0x11, 0x13, 0xFF, 0x00}; (void)!write(m, data, sizeof data); usleep(100000);
        return hex(port.readBytes(64)); });
    child("the adapter is unplugged; readBytes: gives", [] { int m, s; char name[128]; openpty(&m, &s, name, nullptr, nullptr); close(s);
        auto port = Serial::SerialPort::open(name, 115200); if (!port) return std::string("could not open the pty");
        auto idle = port.readBytes(64);          // a quiet line first: empty, no error
        close(m); usleep(50000); auto b = port.readBytes(64); return "an empty result, as for a quiet line (" + std::to_string(b._buf.size()) + " bytes)"; });
    child("readBytes: 2^40 on an idle port", [] { int m, s; char name[128]; openpty(&m, &s, name, nullptr, nullptr); close(s);
        auto port = Serial::SerialPort::open(name, 115200); auto b = port.readBytes(1LL << 40); return std::to_string(b._buf.size()) + " bytes"; });
    child("open: \"<pty>\\0junk\" baud:9600", [] { int m, s; char name[128]; openpty(&m, &s, name, nullptr, nullptr); close(s);
        auto port = Serial::SerialPort::open(std::string(name) + std::string(1, '\0') + "junk", 9600); return std::string(port ? "opened the pty (the part before the NUL)" : "not opened"); });
}
