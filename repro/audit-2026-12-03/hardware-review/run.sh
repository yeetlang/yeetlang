#!/usr/bin/env bash
# Review of Yeet.Hardware.{GPIO, I2C, SPI, Serial, USB} (2026-12-06). No hardware needed.
#   hw1     — what I2C, SPI and USB put on the wire for arguments that do not fit (ioctl is
#             replaced by a recorder in the probe), and a serial port over a pseudo-terminal:
#             binary data, a line that goes away, a huge count, a NUL in the path  (H-1..H-6)
#   usbfuzz — 400,000 random and mutated descriptor blobs through the USB parsers under
#             AddressSanitizer + UBSan                                               (sound)
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; for m in Yeet.Core Yeet.Hardware.I2C Yeet.Hardware.SPI Yeet.Hardware.USB Yeet.Hardware.Serial; do INC="$INC -I$M/$m/extern"; done
g++ -std=c++17 -w -O1 $INC "$HERE/hw1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Hardware.I2C/extern/yeet_hardware_i2c.cpp" "$M/Yeet.Hardware.SPI/extern/yeet_hardware_spi.cpp" "$M/Yeet.Hardware.USB/extern/yeet_hardware_usb.cpp" "$M/Yeet.Hardware.Serial/extern/yeet_hardware_serial.cpp" -lpthread -lutil -o "$B/hw1" || exit 1
echo "##### hw1"; "$B/hw1" 2>&1
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined -I"$M/Yeet.Core/extern" -I"$M/Yeet.Hardware.USB/extern" "$HERE/usbfuzz.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Hardware.USB/extern/yeet_hardware_usb.cpp" -lpthread -o "$B/usbfuzz" || exit 1
echo "##### usbfuzz"; "$B/usbfuzz" 2>&1 | grep "blobs:\|ERROR: AddressSanitizer\|runtime error" | head -5
