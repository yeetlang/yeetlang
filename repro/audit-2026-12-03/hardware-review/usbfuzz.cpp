// Random and mutated descriptor blobs through the two USB parsers, under AddressSanitizer + UBSan.
#include "yeet_hardware_usb.h"
#include <cstdio>
#include <random>
using namespace Yeet::Hardware::USB;
int main() {
    std::mt19937 rng(20261206); long parsed = 0, refused = 0, ifaces = 0, eps = 0;
    const unsigned char good[] = {9,2,32,0,1,1,0,0x80,50, 9,4,0,0,2,0xFF,0,0,0, 7,5,0x81,2,0,2,0, 7,5,0x02,2,0,2,0, 9,2,0,0,0,0,0,0,0};
    for (int i = 0; i < 400000; ++i) {
        std::string b;
        if (i % 2) { b.assign((const char*)good, sizeof good); int m = 1 + rng() % 6; for (int k = 0; k < m; ++k) { size_t at = rng() % b.size(); switch (rng() % 3) { case 0: b[at] = (char)rng(); break; case 1: b.erase(at, 1 + rng() % 4); if (b.empty()) b = "x"; break; default: b.insert(at, 1, (char)rng()); } } }
        else { b.resize(rng() % 80); for (auto& c : b) c = (char)rng(); if (b.size() > 1 && rng() % 2) b[1] = (rng() % 2) ? 2 : 1; }
        Yeet::Core::Bytes bytes(b.data(), b.size());
        try { auto c = USB::parseConfigDescriptor(bytes); ++parsed; ifaces += c->interfaceCount(); for (int64_t k = 0; k < c->interfaceCount(); ++k) { auto f = c->interfaceAt(k); eps += f->endpointCount(); for (int64_t e = 0; e <= f->endpointCount(); ++e) (void)f->endpointAt(e); } } catch (const USBException&) { ++refused; }
        try { (void)USB::parseDeviceDescriptor(bytes); } catch (const USBException&) {}
    }
    printf("   400000 blobs: %ld parsed as a configuration (%ld interfaces, %ld endpoints), %ld refused; no sanitizer report\n", parsed, ifaces, eps, refused);
}
