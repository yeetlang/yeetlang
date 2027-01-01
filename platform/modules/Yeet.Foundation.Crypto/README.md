# Yeet.Foundation.Crypto — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.Crypto is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. Moved out of `platform/stdlib` in step P6, which emptied and removed the stdlib.

`yeet test` runs its Yeet suites; `yeet-platform test Yeet.Foundation.Crypto` runs them and `tests/cpp` against the scratch SDK; the gate runs both for every installed module.

**CRYPTO-6/CRYPTO-7.**

* **Raw-key AEAD** (`AES`): `aeadSeal:key:nonce:aad:` / `aeadOpen:key:nonce:aad:` —
  AES-256-GCM under a caller-supplied 32-byte key and 12-byte nonce, ciphertext
  with the 16-byte tag appended, `aeadOpen:` throws on authentication failure.
  The per-frame wire primitive (microseconds): derive the session key once
  (`Crypto.pbkdf2…` or `KeyPair sharedSecretWith:`), fresh nonce per frame, and
  never reuse a (key, nonce) pair. The passphrase pair `encrypt:`/`decrypt:`
  stays the at-rest format (KDF per call, deliberately expensive).
* **Self-signed certificates** (`Certificate`): `selfSignedWith:subject:days:`
  mints an X.509 v3 (SHA-256, CA:FALSE, random serial) from an in-process
  `KeyPair`, and the `pem` property serialises any certificate back to PEM.
  Pairs with Sockets' `TLSContext serverWithCertificate:key:`.
* **argon2 is required**: the manifest
  lists libargon2 in `build.system_libraries`, so building Crypto needs
  libargon2-dev and a program that links Crypto needs `libargon2.so` at run time
  (Debian: `libargon2-1`). `<argon2.h>` is included by the .cpp, not the header.
  `Password.hash` always uses argon2id; PBKDF2 (`hash:iterations:`) is there for
  callers who ask for it.

Tests: `CryptoAeadTests.yeet`; the TLS halves are exercised end to end in
Sockets' `TLSTests.yeet`.
