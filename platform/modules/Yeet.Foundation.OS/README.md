# Yeet.Foundation.OS — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.OS is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. Moved out of `platform/stdlib` in step P6, which emptied and removed the stdlib.

`yeet test` runs its Yeet suites; `yeet-platform test Yeet.Foundation.OS` runs them and `tests/cpp` against the scratch SDK; the gate runs both for every installed module.

**PROC-5.** `[System localAddresses]`
returns this machine's IPv4 interface addresses (getifaddrs) as
`InterfaceAddress` records — `name` / `ipv4` / `netmask` / `isLoopback` / `isUp`,
one per address, loopback included. A host can show "reachable at
`kavik://<ipv4>:<port>`" and a discovery sweep derives its subnet from
`ipv4` + `netmask` instead of shelling out to `hostname -I` / `ip`. Tests:
`SystemInfoTests.yeet` (testLocalAddresses).
