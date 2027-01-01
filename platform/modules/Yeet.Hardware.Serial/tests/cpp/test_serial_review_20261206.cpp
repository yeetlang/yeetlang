// Review of Yeet.Hardware.Serial (H-2 … H-5). Each failed before its fix.
// See the  adversarial review, "Hardware".
//
//   H-2  received 0x0D bytes arrived as 0x0A (the line's CR-to-NL translation was left on)
//   H-3  a port that had gone away read as a quiet line for ever
//   H-4  a NUL in the path opened the device named by the part before it; no close-on-exec
//   H-5  readBytes: allocated its whole count before reading
//   H-7  a baud rate outside five values silently became 9600 (owner : the
//        standard rates are supported; anything else raises)
//
// No hardware: a pseudo-terminal stands in for the line. The test holds the master end
// (the "device"); the SerialPort opens the slave end by name.
#include <catch2/catch_all.hpp>
#include "yeet_hardware_serial.h"

#include <chrono>
#include <fcntl.h>
#include <pty.h>
#include <termios.h>
#include <string>
#include <thread>
#include <unistd.h>

using ::Yeet::Core::Bytes;
using ::Yeet::Hardware::Serial::SerialPort;

namespace {
struct Line {
    int device = -1;                 // the master end
    std::string name;                // the slave's path
    Line() { int slave = -1; char n[128]; REQUIRE(::openpty(&device, &slave, n, nullptr, nullptr) == 0); name = n; ::close(slave); }
    ~Line() { if (device >= 0) ::close(device); }
    void send(const std::string& bytes) { REQUIRE(::write(device, bytes.data(), bytes.size()) == (ssize_t)bytes.size()); }
    void unplug() { ::close(device); device = -1; }
};
std::string read_all(SerialPort& port, size_t want) {
    std::string got;
    for (int i = 0; i < 200 && got.size() < want; ++i) {
        Bytes b = port.readBytes(4096);
        got.append(b._buf.begin(), b._buf.end());
        if (got.size() < want) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return got;
}
}  // namespace

TEST_CASE("H-2: every byte value arrives unchanged", "[serial][review-20261206]") {
    Line line;
    SerialPort port = SerialPort::open(line.name, 115200);
    REQUIRE(port.isOpen());
    std::string all;
    for (int c = 0; c < 256; ++c) all.push_back((char)c);
    line.send(all);
    const std::string got = read_all(port, 256);
    REQUIRE(got.size() == 256);
    CHECK((unsigned char)got[0x0D] == 0x0D);      // was 0x0A: carriage return translated to newline
    CHECK(got == all);
    line.send(std::string("\r\n\r\r\n", 5));
    CHECK(read_all(port, 5) == std::string("\r\n\r\r\n", 5));
}

TEST_CASE("H-3: a port that has gone away raises; a quiet one reads empty", "[serial][review-20261206]") {
    Line line;
    SerialPort port = SerialPort::open(line.name, 9600);
    REQUIRE(port.isOpen());
    CHECK(port.readBytes(64)._buf.empty());       // quiet: empty, no error
    CHECK(port.readBytes(64)._buf.empty());
    line.send("last");
    CHECK(read_all(port, 4) == "last");
    line.unplug();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_THROWS_AS(port.readBytes(64), ::Yeet::Core::Exception);                 // was: empty, like a quiet line
    CHECK_THROWS_AS(port.readBytes(64), ::Yeet::Core::Exception);
    port.close();
    CHECK_THROWS_AS(port.readBytes(64), ::Yeet::Core::HandleClosedException);     // unchanged: closed is closed
}

TEST_CASE("H-4: a path with a NUL byte does not open; the descriptor is close-on-exec", "[serial][review-20261206]") {
    Line line;
    SerialPort tricky = SerialPort::open(line.name + std::string(1, '\0') + "junk", 9600);
    CHECK_FALSE(tricky.isOpen());                 // was: opened the pty named before the NUL
    REQUIRE_NOTHROW(tricky.close());
    // every descriptor this process holds on the slave must be close-on-exec
    SerialPort port = SerialPort::open(line.name, 9600);
    REQUIRE(port.isOpen());
    int found = 0;
    for (int fd = 3; fd < 256; ++fd) {
        char link[64], target[256];
        std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        ssize_t n = ::readlink(link, target, sizeof target - 1);
        if (n <= 0) continue;
        target[n] = 0;
        if (line.name == target) { ++found; CHECK((::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0); }   // was 0
    }
    CHECK(found == 1);
}

TEST_CASE("H-5: readBytes: with a huge count reads what is there", "[serial][review-20261206]") {
    Line line;
    SerialPort port = SerialPort::open(line.name, 9600);
    REQUIRE(port.isOpen());
    CHECK(port.readBytes(int64_t(1) << 40)._buf.empty());            // was: std::bad_alloc
    line.send("abc");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Bytes b = port.readBytes(INT64_MAX);
    CHECK(std::string(b._buf.begin(), b._buf.end()) == "abc");
    CHECK(port.readBytes(0)._buf.empty());
    CHECK(port.readBytes(-5)._buf.empty());
}

TEST_CASE("H-7: the standard baud rates are set as asked", "[serial][review-20261206]") {
    struct Rate { int64_t baud; speed_t speed; };
    const Rate rates[] = { {1200, B1200}, {9600, B9600}, {19200, B19200}, {115200, B115200},
                           {230400, B230400}, {460800, B460800}, {921600, B921600}, {1000000, B1000000}, {4000000, B4000000} };
    for (const auto& r : rates) {
        INFO("baud " << r.baud);
        Line line;
        SerialPort port = SerialPort::open(line.name, r.baud);
        REQUIRE(port.isOpen());
        struct termios tty{};
        REQUIRE(::tcgetattr(line.device, &tty) == 0);          // the line's settings, read from the device end
        CHECK(::cfgetospeed(&tty) == r.speed);                 // 230400 and up were B9600
        CHECK(::cfgetispeed(&tty) == r.speed);
    }
}

TEST_CASE("H-7: an unsupported baud rate raises; nothing is opened", "[serial][review-20261206]") {
    Line line;
    for (int64_t baud : { (int64_t)12345, (int64_t)0, (int64_t)-9600, (int64_t)115201, (int64_t)9601, (int64_t)INT64_MAX }) {
        INFO("baud " << baud);
        CHECK_THROWS_WITH(SerialPort::open(line.name, baud), Catch::Matchers::ContainsSubstring("is not a supported baud rate"));   // was: opened at 9600
    }
    // the rate is judged before the path: a missing device with a bad rate still raises
    CHECK_THROWS_AS(SerialPort::open("/dev/yeet-no-such-device", 12345), ::Yeet::Core::Exception);
    // and a good rate on a missing device is still a port that tests as closed
    CHECK_FALSE(SerialPort::open("/dev/yeet-no-such-device", 230400).isOpen());
    CHECK(yeet_hardware_serial_open(line.name.c_str(), 12345) == nullptr);   // the C entry point: no substitute rate either
}
