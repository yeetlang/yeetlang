# serial-link — Yeet.Hardware.Serial on real ttys

No hardware needed. socat joins two pseudo-terminals into a virtual null-modem
cable (`Cable`); each end is opened with `[SerialPort open:baud:]` by path,
exactly as `/dev/ttyUSB0` would be. The demo opens one end as the host and
starts itself on the other as a device in its own process, then runs 17 checks:

- INFO (retried while the device starts), 20 PINGs with the round-trip time
- UTF-8 echo, SUM, a line written in three pieces
- 50 commands pipelined before reading any answer
- BLOB 4096 (binary, device → host) and UPLOAD 64 KiB (binary, host → device, checksummed)
- an unknown command, STATS, QUIT → BYE and the device exits 0
- a second device on the same cable answers
- the cable pulled: the host's port fails and the device exits 3
- a closed port refuses a write with `HandleClosedException`

```
sudo apt install socat        # Serial's system dependency (check_deps.sh lists it)
cd demos/serial-link
yeet build && ./serial-link   # → serial-link: 17/17 checks ok (…)
yeet test                     # LinkTests: framing and the device protocol, 7 tests
```

`./serial-link --device <path> [--baud N]` runs only the device, so the host
side can be anything that speaks the protocol (e.g. `screen <path> 115200`).

## Layout

```
src/Cable.yeet    the virtual cable: socat, both ends linked under a temp dir; unplug kills it
src/Link.yeet     line and byte framing over a SerialPort (buffered, deadlines, partial writes)
src/Device.yeet   the simulated device: INFO PING ECHO SUM BLOB UPLOAD STATS QUIT
src/Checks.yeet   ✓/✗ lines and the tally
main.yeet         host mode (the 17 checks) or --device mode
tests/LinkTests.yeet
demo.gate.json    the gate runs it at YEET_LANES 1 and 2
```

## What it showed about the API

`readBytes:` never waits: it returns what is pending, empty when the line is
quiet, and throws once the line is gone. There is no blocking read, read
timeout, `readLine`, or `writeBytes:`; `Link` builds lines and deadlines on top,
and binary goes out through `writeString:` with `[bytes toString]` (every byte
value 0x00–0xFF survives, checked by Serial's `SerialLineTests`).
