# YeetCoin — proof-of-work mining on the worker pool (the third demo-as-bug-finder)

Invent a coin, set the pool loose on it. Every block is one round: a Coordinator of `Miner` units
racing over a partitioned nonce space (nonce = id + k·miners, so no header is hashed twice); the first
SHA-256 under the difficulty claims the block with an atomic `compareAndSet:` on a `BrokerFlag`; the
rest see the flag and stop. A round that overruns its cap is cancelled by the Coordinator's deadline,
and the running miners notice through the advisory `isCancelled` token in their hot loop — which is what
this demo is for. Difficulty retargets per block toward a target time. After the last block an audit
Coordinator re-verifies every block with `setFailFast:`.

```
cd demos/yeetcoin
yeet run                                   # 10 blocks, 4 miners, 300 ms target per block
yeet run -- --blocks 20 --miners 8 --target 500 --cap 4000
yeet run -- --cap 40 --miners 6            # rounds get capped: queued miners DROPPED, running ones cancelled, misses ease the difficulty
yeet run -- --tamper 3                     # rewrite block 3 after minting: the fail-fast audit catches it
yeet run -- --quiet                        # no HUD redraws (the final frame and the [blocks] feed on stderr only)
YEET_LANES=2 yeet run                      # the bus Broker's lane is a worker lane: continuations run there
yeet test                                  # the rules (pure) and the units against a real Coordinator
```

```
  YEETCOIN   height 5 of 5   difficulty 3:1 (~65k hashes/block)   6 miners   audit passed
  rounds 6   misses 1   late claims 1   hashes 34k   this round 22 ms   target 300 ms, cap 40 ms
  miners that stopped on a sibling's claim: 24   on the round's deadline (isCancelled): 2

  #0  000061280513…  nonce 5971  miner-1  19 ms  3k hashes  @ 3:16
  #1  0003a1351af0…  nonce 8581  miner-1  14 ms  3k hashes  @ 3:8
  ...
  last: block:14059:0000532dbe6f…:2344
```

Difficulty is `zeros:nibble` — a hash qualifies with `zeros` leading hex zeros and the next digit below
`nibble` (1..16); expected work is 16^zeros · 16/nibble, so one retarget step is a factor of two, not
sixteen. A miner's value is `block:<nonce>:<hash>:<hashes>` (the one claimant), `late:<nonce>` (met the
difficulty but lost the claim race), `lost:<hashes>` (saw a sibling's claim) or `cancelled:<hashes>` (saw
the token); a miner never throws. Queued miners a deadline never started are DROPPED in the result set.

## What it exercises

| Feature | Where |
|---|---|
| **The advisory cancel token in a hot loop** — `[self isCancelled]` every 256 hashes | `Miner#run`; `--cap` makes rounds hit it; the HUD counts them |
| **A claim as `compareAndSet:`** on a `BrokerFlag` from pool threads; `BrokerCounter add:` batched | `Miner` (the "late claims" counter is the race's loser, observed) |
| **Coordinator chained from a continuation** on a worker lane, via a void send to a serialized object that starts the next group | `Mint#roundDone:` → `startRound` |
| `setFailFast:` | the audit (`--tamper` makes it fire; the dropped verifiers show as "unchecked") |
| `executeWithTimeout:then:` as a round cap; misses ease the difficulty | `Mint` |
| Crypto's `sha256:` under contention, a `TimerHandler` as the program's root, a loop-pumped main | throughout |

## What it found (2026-10-26) — see PLATFORM-BACKLOG §3i

1. **The program ended between two rounds under `YEET_LANES`** (EventLoop). The continuation on the worker
   lane first queues `roundDone:` to main, then releases the group's liveness handle; `runUntilEmpty` saw no
   ref'd handle and returned before main drained the queued send that would have registered the next
   round's handle. Fixed: `runUntilEmpty` drains the current lane's queued work before concluding "empty".
   Pinned deterministically in `test_coordinator_lanes.cpp`.
2. **`Mint me = self;` lowered to a raw `this`** — the fifth hand-out position after return / property /
   argument / capture. Fixed (`gen_var_decl` → `_gen_arg`), pinned.
3. **A test that throws anything but a `TestFailure` aborted the whole test binary** with a crash trace.
   Fixed: the generated TestMain records it as that test failing ("threw: …").
4. **A serialized object with no owner silently dropped its queued sends** — the Mint's only owner was
   main's local; under `YEET_LANES` the cross-lane `roundDone:` is a weak post, the Mint was gone when main
   drained it, and the program exited with nothing minted and no diagnostic. The demo roots the Mint in the
   timer-registered `Ticker`. **Ruled 2026-10-27: that is a message sent to null** — the queued send now raises
   `NullReferenceException` on the home lane, reported by the drain (and the rest of the batch still runs).
5. Re-hit: a send on an element of an UNTYPED `Array` (`[[[s split:":"] at:0] toInt]`) takes the unknown-type
   `->` default and fails in g++ — manifest selectors carry no `element_type`; bind to a typed local first.
   Minor: the crash header's `line=/file=` is the last line marker executed, not the throwing frame (the
   frame list below it is right).

Whole-program ThreadSanitizer: clean at `YEET_LANES=1/2/3`, including capped rounds and the tampered audit.
