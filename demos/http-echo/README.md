# http-echo

A minimal HTTP **server** and a real HTTP **client** in one program, talking over loopback.

The server is hand-rolled on raw `Socket`s: it accepts a connection, reads the request line
and headers with `readLine`, reads a `Content-Length` body, routes on method + path, and writes
a framed `HTTP/1.1` response. The client is `Yeet.Net.HTTP` (libcurl) making three real requests:

- `GET /` → `yeet-http-demo`
- `GET /hello?name=Ada` → `hello, Ada`
- `POST /echo` (body `ping`) → `echo:ping`
- `GET /nope` → `404 not found` (the error path)

## Why it is shaped this way

`Yeet.Net.HTTP`'s sync API blocks the calling thread, and so does a `Socket` `accept`/`readLine`
loop. Two blocking loops cannot share one lane, so:

- the **server** runs on **main** (its blocking loop owns that lane);
- the **client** runs on a **Coordinator unit** — a worker-pool lane — exactly as the HTTP
  module's docs direct ("call the sync API from a worker, never the UI thread").

Only the port number (a value) crosses between the lanes, so there is no cross-lane homing hop,
and the demo passes TSan at `YEET_LANES=1` and `2`.

## P2-16

The request parsing here is hand-rolled because the stdlib has an HTTP client but **no HTTP
server module**. That parsing is the most-attacked code a server contains, and every server app
currently re-writes it. This demo is the reference until a server module lands; it is also the
case for adding one.

```
yeet build && ./http-echo
```

Expected tail:

```
http-echo: 4/4 requests ok, 4 served
```
