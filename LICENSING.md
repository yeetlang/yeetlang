# Licensing

Yeet is free software. Two documents govern it:

- **[`LICENSE`](LICENSE)** — the GNU General Public License, version 3. It covers everything
  in this repository.
- **[`LICENSE.RUNTIME-EXCEPTION`](LICENSE.RUNTIME-EXCEPTION)** — the Yeet Runtime Library
  Exception, an additional permission under GPLv3 §7, modeled on the GCC Runtime Library
  Exception. It covers the parts of Yeet that end up inside the programs you build.

## What that means

**Programs you write in Yeet are yours.** A compiled Yeet program contains pieces of the Yeet
runtime — inline code from the standard-library headers, and the runtime libraries it links.
On its own, the GPL would make the whole program GPL. The runtime exception lifts that: you may
distribute a program built with Yeet under any terms you choose, open source or proprietary,
and you need not publish its source. Your choice of C++ compiler, linker and operating system
does not affect this.

**Yeet itself stays free.** If you modify the toolchain — the transpiler, the `yeet` CLI, the
native lexer/parser, the standard library — and distribute your version, the GPLv3 applies in
full: your version's source must be available under the GPLv3. A closed-source fork of Yeet is
not permitted.

**The two are tied together.** The runtime exception applies only to programs built with a
free Yeet — the one distributed here, or a modified version that is itself distributed under
the GPLv3. A program built with a Yeet that is not free does not receive the exception, and is
subject to the GPLv3 in full. (This is the same "eligible compilation process" rule the GCC
exception uses, for the same reason.)

## Where it is written down

- Every shipped runtime source — the C++ and Yeet sources under `platform/modules/**`
  (excluding `tests/`, `parked/` and `live/` harnesses), plus `platform/Testing.yeet` and
  `platform/Coverage.yeet` — carries the SPDX line
  `GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0`. Test and harness files are
  covered by the repository `LICENSE` without a per-file marker; the gate enforces this
  (`platform/transpiler/tests/test_spdx.py`).
- The installed SDK (`~/.config/yeet/sdk`) and every `yeet release` folder carry copies of both
  license texts, so a shipped program's provenance is documented next to it.
- The demos under `demos/` and the examples in `app_kit/` are additionally offered under the
  MIT license (see `demos/LICENSE`), so they can be copied into your own programs without
  thought.
- Vendored third-party code is listed, with its own licenses, in
  `platform/vendor/stb/THIRD_PARTY.md`. System libraries a module links (OpenSSL, libcurl,
  SQLite, ALSA, …) are under their own licenses and are not distributed with Yeet.

This page is a summary. The license texts govern.
