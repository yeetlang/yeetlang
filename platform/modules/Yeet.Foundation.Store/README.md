# Yeet.Foundation.Store — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.Store is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. New in Homelane.

**The Store is Homelane's shared-state lever.** Every Yeet object lives on the lane that created it and a call from another lane is carried to it and waited for — the right default, and the wrong shape for state that many threads *read*: a snapshot every agent decides on, a quota every lane takes from, a phase flag. The Store holds such state as **values under string keys** and is a `service`: any thread calls it directly, the C++ locks, no hop, no round trip.

```yeet
import Yeet.Foundation.Store: Store;

Store town = [Store named:"town"];          // process-wide: the same name is the same store
[town setString:"snapshot" to:snap];        // main writes once per tick …
String s = [town string:"snapshot" or:""];  // … every unit reads it where it runs
Int n = [town add:"ticks" by:1];            // the atomic members: add:by:, tryTake:by:,
                                            // compareAndSet:from:to:, setIfAbsent:to:
```

Values only — `Int`, `Float`, `Bool`, `String`, `Bytes`, `DataTree` (deep-copied in and out). A key holds whatever type was last set; reading it as another type is nil (`or:` falls back). **`get` then `set` is not a transaction**: another thread may write between your read and your write. The atomic members do the read and the write under one lock; that is what they are for.

The Broker's cells (`counter:initial:`, `flag:initial:`, `status:initial:`) are the Store's ancestors and remain the Broker-local rendezvous; the Store is the general one. `demos/zombie_town` reads its tick snapshot through a Store.

`yeet test` runs its Yeet suite (`tests/StoreTests.yeet`); `yeet-platform test Yeet.Foundation.Store` runs it and `tests/cpp` against the scratch SDK; the TSan lane runs `tests/tsan/test_store_tsan.cpp` (4 writers × 4 readers, conservation checked); the gate runs all three.
