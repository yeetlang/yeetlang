# sse_chat — the §7 server shape, as a demo

A broadcast server on `Yeet.Net.Sockets`: every message POSTed to `/say` is fanned out to every open
**Server-Sent Events** stream on `/events`. It is the server shape of `HOMELANE-design.md` §7 — spike 3
(§7.2, §12) promoted to a whole-program demo — and the transport §7.2 recommends: an SSE downstream the
client cannot write to, ordinary `POST` upstream, HTTP parsed by hand (there is no HTTP *server* module;
`Yeet.Net.HTTP` is a libcurl client).

```
yeet run                                   # 4 subscribers, 20 messages, every 20 ms
yeet run -- --clients 16 --ticks 30        # more of both
YEET_LANES=2 yeet run                       # accepted connections shard across 2 reactor lanes
```

The demo is self-driving (like `relay`): it opens its own subscribers over loopback, POSTs a stream of
messages, checks every subscriber received every broadcast, prints `done: N broadcasts` and exits — non-zero
if any delivery was missed. A real client is the same conversation:

```
curl -N localhost:47400/events          # subscribe (one terminal)
curl -d 'hello' localhost:47400/say     # broadcast (another)
```
or in a browser, `new EventSource("/events")` and `fetch("/say", {method:"POST", body:"hi"})`.

## What it demonstrates about lanes

- **The runtime shards accepted connections across reactor lanes.** `onConnection:` round-robins each new
  connection onto a worker lane and re-homes it there (`YEET_LANES=auto`, or an explicit count; `0`/unset =
  one lane). A `Conn` created inside the handler is homed on that lane, so its parse buffer and socket writes
  are inline — per-connection parsing runs in parallel, no locks.
- **The room is one object the handlers tell.** `Hub` is homed on main; a POST handler on any reactor lane
  does `[hub broadcast:…]` (a void send → posted to main). The broadcast writes one frame to each stream,
  and a write to a stream homed on another reactor lane is itself a post to that lane (§7.1 / D11) — N
  streams fanned out by N reactors, not serially. No lock anywhere; the fan-out is TSan-clean at 1 and 2
  lanes, a vanished peer is shed where its socket lives.

## Files

- `src/Http.yeet` — the hand-rolled request parser (pure; unit-tested in `tests/HttpTests.yeet`).
- `src/Conn.yeet` — one connection's reactor-homed HTTP state; routes `GET /events` and `POST /say`.
- `src/Hub.yeet` — the main-homed room: the open streams by fd, the broadcast fan-out, shed-on-failure.
- `src/SseClient.yeet` — an in-process subscriber that counts received frames (the demo's checker).
- `src/Driver.yeet` — the clock/root: POSTs the messages, verifies delivery, prints `done:`, tears down.

## Notes / known limits (spike-3 findings)

- The hand-rolled HTTP is minimal: one request per connection (POST replies 204 and closes; the SSE stream
  stays open), no chunked encoding, no query strings, no keep-alive reuse. Enough for SSE + POST; a general
  server is more.
- The `Driver`'s loopback `connect` is a blocking call on its lane (the H6 note at build time) — fine for a
  self-driving demo; a production POSTer would not block a reactor.
- Gaps this shape runs into, for the platform backlog: no HTTP *server* module; `Yeet.Net.WebSocket`'s
  `accept:` has no `Origin`/idle/size-cap; no Yeet-facing lane identity for debugging a sharded server.
